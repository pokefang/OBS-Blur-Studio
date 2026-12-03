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

#include "power-window.h"

#include <graphics/math-defs.h>
#include <graphics/vec2.h>

#include <math.h>

#define T_(s) obs_module_text(s)

void pb_window_read(struct pb_window *win, obs_data_t *settings)
{
	win->shape = (enum pb_window_shape)obs_data_get_int(settings, PB_S_SHAPE);
	win->center_x = (float)obs_data_get_double(settings, PB_S_CENTER_X);
	win->center_y = (float)obs_data_get_double(settings, PB_S_CENTER_Y);
	win->width = (float)obs_data_get_double(settings, PB_S_WIDTH);
	win->height = (float)obs_data_get_double(settings, PB_S_HEIGHT);
	win->rotation = (float)obs_data_get_double(settings, PB_S_ROTATION);
	win->roundness = (float)obs_data_get_double(settings, PB_S_ROUNDNESS);
	win->feather_in = (float)obs_data_get_double(settings, PB_S_FEATHER_IN);
	win->feather_out = (float)obs_data_get_double(settings, PB_S_FEATHER_OUT);
}

void pb_window_add_properties(obs_properties_t *props)
{
	obs_property_t *p = obs_properties_add_list(props, PB_S_SHAPE, T_("PowerBlur.Shape"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("PowerBlur.Shape.Rectangle"), PB_SHAPE_RECTANGLE);
	obs_property_list_add_int(p, T_("PowerBlur.Shape.Ellipse"), PB_SHAPE_ELLIPSE);

	p = obs_properties_add_float_slider(props, PB_S_CENTER_X, T_("PowerBlur.CenterX"), 0.0, 100.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, PB_S_CENTER_Y, T_("PowerBlur.CenterY"), 0.0, 100.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, PB_S_WIDTH, T_("PowerBlur.Width"), 0.0, 200.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, PB_S_HEIGHT, T_("PowerBlur.Height"), 0.0, 200.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, PB_S_FEATHER_OUT, T_("PowerBlur.FeatherOuter"), 0.0, 50.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("PowerBlur.FeatherOuter.Description"));
}

void pb_window_add_advanced(obs_properties_t *props)
{
	obs_property_t *p =
		obs_properties_add_float_slider(props, PB_S_ROTATION, T_("PowerBlur.Rotation"), -180.0, 180.0, 0.5);
	obs_property_float_set_suffix(p, "°");
	p = obs_properties_add_float_slider(props, PB_S_ROUNDNESS, T_("PowerBlur.Roundness"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, PB_S_FEATHER_IN, T_("PowerBlur.FeatherInner"), 0.0, 50.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("PowerBlur.FeatherInner.Description"));
}

void pb_window_refresh(obs_properties_t *props, obs_data_t *settings, bool on)
{
	static const char *keys[] = {PB_S_SHAPE,  PB_S_CENTER_X, PB_S_CENTER_Y,  PB_S_WIDTH,     PB_S_HEIGHT,
				     PB_S_ROTATION, PB_S_FEATHER_IN, PB_S_FEATHER_OUT};
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		obs_property_set_visible(obs_properties_get(props, keys[i]), on);
	obs_property_set_visible(obs_properties_get(props, PB_S_ROUNDNESS),
				 on && obs_data_get_int(settings, PB_S_SHAPE) == PB_SHAPE_RECTANGLE);
}

void pb_window_params_init(struct pb_window_params *p, gs_effect_t *effect)
{
	p->frame_size = gs_effect_get_param_by_name(effect, "frame_size");
	p->center = gs_effect_get_param_by_name(effect, "mask_center");
	p->half = gs_effect_get_param_by_name(effect, "mask_half");
	p->rot = gs_effect_get_param_by_name(effect, "mask_rot");
	p->round = gs_effect_get_param_by_name(effect, "mask_round");
	p->feather_in = gs_effect_get_param_by_name(effect, "feather_in");
	p->feather_out = gs_effect_get_param_by_name(effect, "feather_out");
	p->shape = gs_effect_get_param_by_name(effect, "mask_shape");
}

void pb_window_set(const struct pb_window_params *p, const struct pb_window *win, uint32_t w, uint32_t h, float dx,
		   float dy)
{
	const float fw = (float)w;
	const float fh = (float)h;
	const float short_side = fw < fh ? fw : fh;
	const float hx = win->width * 0.005f * fw;
	const float hy = win->height * 0.005f * fh;
	const float small_half = hx < hy ? hx : hy;
	const float rad = RAD(win->rotation);
	struct vec2 v;

	vec2_set(&v, fw, fh);
	gs_effect_set_vec2(p->frame_size, &v);
	vec2_set(&v, (win->center_x + dx) * 0.01f * fw, (win->center_y + dy) * 0.01f * fh);
	gs_effect_set_vec2(p->center, &v);
	vec2_set(&v, hx, hy);
	gs_effect_set_vec2(p->half, &v);
	vec2_set(&v, cosf(rad), sinf(rad));
	gs_effect_set_vec2(p->rot, &v);
	gs_effect_set_float(p->round, win->roundness * 0.01f * small_half);
	gs_effect_set_float(p->feather_in, win->feather_in * 0.01f * short_side);
	gs_effect_set_float(p->feather_out, win->feather_out * 0.01f * short_side);
	gs_effect_set_int(p->shape, (int)win->shape);
}
