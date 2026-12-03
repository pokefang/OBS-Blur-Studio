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
 * The power window shape, shared by Power Blur and the Power Key's safety
 * box: its settings, its properties and its shader parameters
 * (data/effects/power-window.inc). Sizes are percent of the frame, the
 * feather percent of the shorter side, rotation in degrees.
 */

#pragma once

#include <obs-module.h>

#define PB_S_SHAPE "shape"
#define PB_S_CENTER_X "center_x"
#define PB_S_CENTER_Y "center_y"
#define PB_S_WIDTH "width"
#define PB_S_HEIGHT "height"
#define PB_S_ROTATION "rotation"
#define PB_S_ROUNDNESS "roundness"
#define PB_S_FEATHER_IN "feather_inner"
#define PB_S_FEATHER_OUT "feather_outer"

enum pb_window_shape {
	PB_SHAPE_RECTANGLE = 0,
	PB_SHAPE_ELLIPSE = 1,
};

struct pb_window {
	enum pb_window_shape shape;
	float center_x, center_y; /* percent of the frame */
	float width, height;      /* percent of the frame */
	float rotation;           /* degrees */
	float roundness;          /* percent of the shorter half size */
	float feather_in, feather_out; /* percent of the shorter side */
};

struct pb_window_params {
	gs_eparam_t *frame_size;
	gs_eparam_t *center;
	gs_eparam_t *half;
	gs_eparam_t *rot;
	gs_eparam_t *round;
	gs_eparam_t *feather_in;
	gs_eparam_t *feather_out;
	gs_eparam_t *shape;
};

void pb_window_read(struct pb_window *win, obs_data_t *settings);
/* The everyday shape settings: Shape, Center X and Y, Width, Height and
 * Feather, in that order. */
void pb_window_add_properties(obs_properties_t *props);
/* The rest, for an Advanced group: Rotation, Corner roundness and Inner
 * feather. */
void pb_window_add_advanced(obs_properties_t *props);
/* Shows the shape settings while the window is `on`, and Corner roundness
 * for the rectangle only. Call from a modified callback. */
void pb_window_refresh(obs_properties_t *props, obs_data_t *settings, bool on);

void pb_window_params_init(struct pb_window_params *p, gs_effect_t *effect);
/* Sets the shape for a `w` x `h` output, moved by (dx, dy) percent. */
void pb_window_set(const struct pb_window_params *p, const struct pb_window *win, uint32_t w, uint32_t h, float dx,
		   float dy);
