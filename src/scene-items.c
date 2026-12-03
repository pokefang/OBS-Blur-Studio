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
 *
 * Parts of this file follow render_item(), render_item_texture() and
 * calculate_bounds_data() in libobs/obs-scene.c (GPL-2.0-or-later,
 * Copyright (C) Lain Bailey and the OBS Studio contributors). Those parts carry
 * only their own license, not the additional terms. See NOTICE.
 */

#include "scene-items.h"

#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Blend modes, same table as obs_blend_mode_params in obs-scene.c            */

static const struct {
	enum gs_blend_type src_color;
	enum gs_blend_type src_alpha;
	enum gs_blend_type dst_color;
	enum gs_blend_type dst_alpha;
	enum gs_blend_op_type op;
} blend_params[] = {
	/* OBS_BLEND_NORMAL */
	{GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_OP_ADD},
	/* OBS_BLEND_ADDITIVE */
	{GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_OP_ADD},
	/* OBS_BLEND_SUBTRACT */
	{GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_OP_REVERSE_SUBTRACT},
	/* OBS_BLEND_SCREEN */
	{GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_INVSRCCOLOR, GS_BLEND_INVSRCALPHA, GS_BLEND_OP_ADD},
	/* OBS_BLEND_MULTIPLY */
	{GS_BLEND_DSTCOLOR, GS_BLEND_DSTALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_OP_ADD},
	/* OBS_BLEND_LIGHTEN */
	{GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_OP_MAX},
	/* OBS_BLEND_DARKEN */
	{GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_ONE, GS_BLEND_OP_MIN},
};

#define BLEND_PARAM_COUNT (sizeof(blend_params) / sizeof(blend_params[0]))

/* ------------------------------------------------------------------------- */
/* Item list                                                                  */

static bool capture_cb(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct pb_item_list *list = param;
	obs_sceneitem_addref(item);
	da_push_back(list->items, &item);
	return true;
}

void pb_item_list_capture(struct pb_item_list *list, obs_scene_t *scene)
{
	da_init(list->items);
	if (scene)
		obs_scene_enum_items(scene, capture_cb, list);
}

void pb_item_list_release(struct pb_item_list *list)
{
	for (size_t i = 0; i < list->items.num; i++)
		obs_sceneitem_release(list->items.array[i]);
	da_free(list->items);
}

long long pb_item_list_find(const struct pb_item_list *list, int64_t id)
{
	if (id <= 0)
		return -1;
	for (size_t i = 0; i < list->items.num; i++) {
		if (obs_sceneitem_get_id(list->items.array[i]) == id)
			return (long long)i;
	}
	return -1;
}

/* ------------------------------------------------------------------------- */
/* Renderer state                                                             */

void pb_item_renderer_init(struct pb_item_renderer *r)
{
	da_init(r->slots);

	struct gs_sampler_info info = {
		.filter = GS_FILTER_POINT,
		.address_u = GS_ADDRESS_CLAMP,
		.address_v = GS_ADDRESS_CLAMP,
		.address_w = GS_ADDRESS_CLAMP,
		.max_anisotropy = 1,
	};
	obs_enter_graphics();
	r->point_sampler = gs_samplerstate_create(&info);
	obs_leave_graphics();
}

void pb_item_renderer_free(struct pb_item_renderer *r)
{
	for (size_t i = 0; i < r->slots.num; i++)
		gs_texrender_destroy(r->slots.array[i].texrender);
	da_free(r->slots);
	gs_samplerstate_destroy(r->point_sampler);
	r->point_sampler = NULL;
}

static struct pb_item_slot *get_slot(struct pb_item_renderer *r, int64_t id)
{
	for (size_t i = 0; i < r->slots.num; i++) {
		if (r->slots.array[i].id == id)
			return &r->slots.array[i];
	}

	struct pb_item_slot *slot = da_push_back_new(r->slots);
	slot->id = id;
	return slot;
}

/* Frees texrenders of items that left the scene. */
static void prune_slots(struct pb_item_renderer *r)
{
	for (size_t i = r->slots.num; i > 0; i--) {
		struct pb_item_slot *slot = &r->slots.array[i - 1];
		if (!slot->seen) {
			gs_texrender_destroy(slot->texrender);
			da_erase(r->slots, i - 1);
		} else {
			slot->seen = false;
		}
	}
}

/* ------------------------------------------------------------------------- */
/* Transform refresh                                                          */

static bool refresh_group_child(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct pb_item_renderer *r = param;
	obs_source_t *source = obs_sceneitem_get_source(item);
	struct pb_item_slot *slot = get_slot(r, obs_sceneitem_get_id(item));
	uint32_t cx = obs_source_get_width(source);
	uint32_t cy = obs_source_get_height(source);

	/* Inside a group, setters only flag the item. Re-setting the rotation
	 * flags it on a size change too, then force_update applies the flag. */
	if (slot->known && (slot->last_cx != cx || slot->last_cy != cy))
		obs_sceneitem_set_rot(item, obs_sceneitem_get_rot(item));
	slot->last_cx = cx;
	slot->last_cy = cy;
	slot->known = true;
	slot->seen = true;

	obs_sceneitem_force_update_transform(item);
	return true;
}

void pb_item_renderer_sync(struct pb_item_renderer *r, const struct pb_item_list *list)
{
	for (size_t i = 0; i < list->items.num; i++) {
		obs_sceneitem_t *item = list->items.array[i];
		obs_source_t *source = obs_sceneitem_get_source(item);
		struct pb_item_slot *slot = get_slot(r, obs_sceneitem_get_id(item));
		uint32_t cx = obs_source_get_width(source);
		uint32_t cy = obs_source_get_height(source);

		/* In a scene (not a group) setters recompute the transform at
		 * once, so re-setting the rotation picks up the new size. */
		if (slot->known && (slot->last_cx != cx || slot->last_cy != cy))
			obs_sceneitem_set_rot(item, obs_sceneitem_get_rot(item));
		slot->last_cx = cx;
		slot->last_cy = cy;
		slot->known = true;
		slot->seen = true;

		if (obs_sceneitem_is_group(item))
			obs_sceneitem_group_enum_items(item, refresh_group_child, r);
	}

	prune_slots(r);
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                    */

static inline bool crop_enabled(const struct obs_sceneitem_crop *c)
{
	return c->left || c->right || c->top || c->bottom;
}

/* Same result as the "crop to bounds" part of calculate_bounds_data(). */
static void calc_bounds_crop(const struct obs_transform_info *info, uint32_t cx, uint32_t cy,
			     struct obs_sceneitem_crop *out)
{
	memset(out, 0, sizeof(*out));

	if (!info->crop_to_bounds || !cx || !cy)
		return;
	if (info->bounds_type != OBS_BOUNDS_SCALE_OUTER && info->bounds_type != OBS_BOUNDS_SCALE_TO_WIDTH &&
	    info->bounds_type != OBS_BOUNDS_SCALE_TO_HEIGHT)
		return;

	struct vec2 scale = info->scale;
	const struct vec2 bounds = info->bounds;
	float width = (float)cx * fabsf(scale.x);
	float height = (float)cy * fabsf(scale.y);

	if (width <= 0.0f || height <= 0.0f || bounds.y <= 0.0f)
		return;

	if (info->bounds_type == OBS_BOUNDS_SCALE_OUTER) {
		float item_aspect = width / height;
		float bounds_aspect = bounds.x / bounds.y;
		bool use_width = !(bounds_aspect < item_aspect);
		float mul = use_width ? bounds.x / width : bounds.y / height;
		vec2_mulf(&scale, &scale, mul);
	} else if (info->bounds_type == OBS_BOUNDS_SCALE_TO_WIDTH) {
		vec2_mulf(&scale, &scale, bounds.x / width);
	} else {
		vec2_mulf(&scale, &scale, bounds.y / height);
	}

	width = (float)cx * scale.x;
	height = (float)cy * scale.y;

	float width_diff = bounds.x - fabsf(width);
	float height_diff = bounds.y - fabsf(height);

	if (!(width_diff < -0.1f || height_diff < -0.1f))
		return;

	bool crop_width = width_diff < -0.1f;
	bool crop_flipped = crop_width ? width < 0.0f : height < 0.0f;
	float crop_diff = crop_width ? width_diff : height_diff;
	float crop_scale = crop_width ? scale.x : scale.y;
	uint32_t mask = crop_width ? (OBS_ALIGN_LEFT | OBS_ALIGN_RIGHT) : (OBS_ALIGN_TOP | OBS_ALIGN_BOTTOM);
	uint32_t align = info->bounds_alignment & mask;
	float overdraw = fabsf(crop_diff / crop_scale);

	float overdraw_tl;
	if (align & (OBS_ALIGN_TOP | OBS_ALIGN_LEFT))
		overdraw_tl = 0.0f;
	else if (align & (OBS_ALIGN_BOTTOM | OBS_ALIGN_RIGHT))
		overdraw_tl = overdraw;
	else
		overdraw_tl = overdraw / 2.0f;
	float overdraw_br = overdraw - overdraw_tl;

	int crop_br, crop_tl;
	if (crop_flipped) {
		crop_br = (int)roundf(overdraw_tl);
		crop_tl = (int)roundf(overdraw_br);
	} else {
		crop_br = (int)roundf(overdraw_br);
		crop_tl = (int)roundf(overdraw_tl);
	}

	if (crop_width) {
		out->right = crop_br;
		out->left = crop_tl;
	} else {
		out->bottom = crop_br;
		out->top = crop_tl;
	}
}

static inline uint32_t cropped_size(uint32_t size, int a, int b, int c, int d)
{
	uint32_t crop = (uint32_t)(a + b + c + d);
	return (crop > size) ? 2 : (size - crop);
}

static const char *pick_technique(bool upscale, enum gs_color_space source_space, enum gs_color_space current_space)
{
	const bool cur_sdr = current_space == GS_CS_SRGB || current_space == GS_CS_SRGB_16F;

	switch (source_space) {
	case GS_CS_SRGB:
	case GS_CS_SRGB_16F:
		if (current_space == GS_CS_709_SCRGB)
			return upscale ? "DrawUpscaleMultiply" : "DrawMultiply";
		break;
	case GS_CS_709_EXTENDED:
		if (cur_sdr)
			return upscale ? "DrawUpscaleTonemap" : "DrawTonemap";
		if (current_space == GS_CS_709_SCRGB)
			return upscale ? "DrawUpscaleMultiply" : "DrawMultiply";
		break;
	case GS_CS_709_SCRGB:
		if (cur_sdr)
			return upscale ? "DrawUpscaleMultiplyTonemap" : "DrawMultiplyTonemap";
		if (current_space == GS_CS_709_EXTENDED)
			return upscale ? "DrawUpscaleMultiply" : "DrawMultiply";
		break;
	}

	return upscale ? "DrawUpscale" : "Draw";
}

static float pick_multiplier(enum gs_color_space source_space, enum gs_color_space current_space)
{
	const bool src_sdr_or_ext = source_space != GS_CS_709_SCRGB;
	const bool cur_sdr_or_ext = current_space != GS_CS_709_SCRGB;

	if (current_space == GS_CS_709_SCRGB && src_sdr_or_ext)
		return obs_get_video_sdr_white_level() / 80.0f;
	if (source_space == GS_CS_709_SCRGB && cur_sdr_or_ext)
		return 80.0f / obs_get_video_sdr_white_level();
	return 1.0f;
}

/* Draws the item's private texture with its scale filter and blend mode. */
static void draw_item_texture(struct pb_item_renderer *r, gs_texture_t *tex, enum obs_scale_type type,
			      enum obs_blending_type blend, const struct matrix4 *draw, enum gs_color_space source_space,
			      enum gs_color_space current_space)
{
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	uint32_t cx = gs_texture_get_width(tex);
	uint32_t cy = gs_texture_get_height(tex);
	bool upscale = false;

	/* libobs keeps the output scale privately. The length of each axis of
	 * the draw transform is the same number without the sign. */
	float scale_x = sqrtf(draw->x.x * draw->x.x + draw->x.y * draw->x.y);
	float scale_y = sqrtf(draw->y.x * draw->y.x + draw->y.y * draw->y.y);
	bool scaled = fabsf(scale_x - 1.0f) > 0.0001f || fabsf(scale_y - 1.0f) > 0.0001f;

	if (type == OBS_SCALE_POINT) {
		gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
		gs_effect_set_next_sampler(image, r->point_sampler);
	} else if (type != OBS_SCALE_DISABLE && scaled) {
		if (scale_x < 0.5f || scale_y < 0.5f) {
			effect = obs_get_base_effect(OBS_EFFECT_BILINEAR_LOWRES);
		} else if (type == OBS_SCALE_BICUBIC) {
			effect = obs_get_base_effect(OBS_EFFECT_BICUBIC);
		} else if (type == OBS_SCALE_LANCZOS) {
			effect = obs_get_base_effect(OBS_EFFECT_LANCZOS);
		} else if (type == OBS_SCALE_AREA) {
			effect = obs_get_base_effect(OBS_EFFECT_AREA);
			upscale = scale_x >= 1.0f && scale_y >= 1.0f;
		}

		gs_eparam_t *dim = gs_effect_get_param_by_name(effect, "base_dimension");
		if (dim) {
			struct vec2 v;
			vec2_set(&v, (float)cx, (float)cy);
			gs_effect_set_vec2(dim, &v);
		}
		gs_eparam_t *dim_i = gs_effect_get_param_by_name(effect, "base_dimension_i");
		if (dim_i) {
			struct vec2 v;
			vec2_set(&v, 1.0f / (float)cx, 1.0f / (float)cy);
			gs_effect_set_vec2(dim_i, &v);
		}
	}

	gs_eparam_t *mult = gs_effect_get_param_by_name(effect, "multiplier");
	if (mult)
		gs_effect_set_float(mult, pick_multiplier(source_space, current_space));

	size_t b = ((size_t)blend < BLEND_PARAM_COUNT) ? (size_t)blend : 0;

	gs_blend_state_push();
	gs_blend_function_separate(blend_params[b].src_color, blend_params[b].dst_color, blend_params[b].src_alpha,
				   blend_params[b].dst_alpha);
	gs_blend_op(blend_params[b].op);

	const char *tech = pick_technique(upscale, source_space, current_space);
	while (gs_effect_loop(effect, tech))
		obs_source_draw(tex, 0, 0, 0, 0, 0);

	gs_blend_state_pop();
}

static void draw_item(struct pb_item_renderer *r, obs_sceneitem_t *item)
{
	obs_source_t *source = obs_sceneitem_get_source(item);
	if (!source || obs_source_removed(source) || !obs_sceneitem_visible(item))
		return;

	uint32_t width = obs_source_get_width(source);
	uint32_t height = obs_source_get_height(source);
	if (!width || !height)
		return;

	struct obs_sceneitem_crop crop;
	struct obs_sceneitem_crop bcrop;
	struct obs_transform_info info;
	struct matrix4 draw;

	obs_sceneitem_get_crop(item, &crop);
	obs_sceneitem_get_info2(item, &info);
	obs_sceneitem_get_draw_transform(item, &draw);
	calc_bounds_crop(&info, cropped_size(width, crop.left, crop.right, 0, 0),
			 cropped_size(height, crop.top, crop.bottom, 0, 0), &bcrop);

	const enum obs_scale_type scale_type = obs_sceneitem_get_scale_filter(item);
	const enum obs_blending_method blend_method = obs_sceneitem_get_blending_method(item);
	const enum obs_blending_type blend_type = obs_sceneitem_get_blending_mode(item);
	const bool nested_scene = obs_source_get_type(source) == OBS_SOURCE_TYPE_SCENE && !obs_sceneitem_is_group(item);
	const bool use_texrender = crop_enabled(&crop) || crop_enabled(&bcrop) || scale_type != OBS_SCALE_DISABLE ||
				   blend_method == OBS_BLEND_METHOD_SRGB_OFF || blend_type != OBS_BLEND_NORMAL ||
				   nested_scene;

	const enum gs_color_space current_space = gs_get_color_space();
	const enum gs_color_space source_space = obs_source_get_color_space(source, 1, &current_space);
	const enum gs_color_format format = gs_get_format_from_space(source_space);

	struct pb_item_slot *slot = get_slot(r, obs_sceneitem_get_id(item));

	if (slot->texrender && (!use_texrender || gs_texrender_get_format(slot->texrender) != format)) {
		gs_texrender_destroy(slot->texrender);
		slot->texrender = NULL;
	}
	if (!slot->texrender && use_texrender)
		slot->texrender = gs_texrender_create(format, GS_ZS_NONE);

	gs_texture_t *tex = NULL;
	if (slot->texrender) {
		uint32_t cx = cropped_size(width, crop.left, crop.right, bcrop.left, bcrop.right);
		uint32_t cy = cropped_size(height, crop.top, crop.bottom, bcrop.top, bcrop.bottom);

		gs_texrender_reset(slot->texrender);
		if (gs_texrender_begin_with_color_space(slot->texrender, cx, cy, source_space)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);
			gs_matrix_scale3f((float)width / (float)cx, (float)height / (float)cy, 1.0f);
			gs_matrix_translate3f(-(float)(crop.left + bcrop.left), -(float)(crop.top + bcrop.top), 0.0f);

			obs_source_video_render(source);

			gs_texrender_end(slot->texrender);
			tex = gs_texrender_get_texture(slot->texrender);
		}
	}

	const bool linear_srgb = !slot->texrender || blend_method != OBS_BLEND_METHOD_SRGB_OFF;
	const bool previous = gs_set_linear_srgb(linear_srgb);

	gs_matrix_push();
	gs_matrix_mul(&draw);
	if (slot->texrender) {
		if (tex)
			draw_item_texture(r, tex, scale_type, blend_type, &draw, source_space, current_space);
	} else {
		obs_source_video_render(source);
	}
	gs_matrix_pop();

	gs_set_linear_srgb(previous);
}

void pb_item_renderer_draw(struct pb_item_renderer *r, const struct pb_item_list *list, size_t first, size_t last)
{
	if (last > list->items.num)
		last = list->items.num;

	for (size_t i = first; i < last; i++)
		draw_item(r, list->items.array[i]);
}
