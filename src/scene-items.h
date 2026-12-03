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

#pragma once

#include <obs-module.h>
#include <util/darray.h>

/*
 * Draws scene items one by one, the way libobs draws them inside a scene.
 * libobs has no public call that renders a single scene item, so this is a
 * port of render_item() from libobs/obs-scene.c built only on exported API.
 * See README.md for what it can and cannot reproduce.
 */

struct pb_item_slot {
	int64_t id;
	gs_texrender_t *texrender;
	uint32_t last_cx;
	uint32_t last_cy;
	bool known; /* last_cx and last_cy are valid */
	bool seen;  /* still in the scene this frame */
};

struct pb_item_renderer {
	DARRAY(struct pb_item_slot) slots;
	gs_samplerstate_t *point_sampler;
};

/* A snapshot of a scene's items, bottom first, each holding a reference. */
struct pb_item_list {
	DARRAY(obs_sceneitem_t *) items;
};

void pb_item_renderer_init(struct pb_item_renderer *r);
/* Must be called inside obs_enter_graphics(). */
void pb_item_renderer_free(struct pb_item_renderer *r);

/* Takes the scene lock only while copying the list. */
void pb_item_list_capture(struct pb_item_list *list, obs_scene_t *scene);
void pb_item_list_release(struct pb_item_list *list);
/* Index of the item with this id, or -1. */
long long pb_item_list_find(const struct pb_item_list *list, int64_t id);

/*
 * Keeps transforms fresh. libobs only refreshes an item's transform from
 * inside the scene's own render when the source changes size, or for items
 * inside groups. In Layers below mode that render never runs, so this does
 * the same refresh through public calls. Call once per frame before drawing.
 */
void pb_item_renderer_sync(struct pb_item_renderer *r, const struct pb_item_list *list);

/*
 * Draws items [first, last) into the current render target with the current
 * matrix, using each item's blend mode. The caller sets up the target, the
 * ortho projection and the blend state reset, as scene_video_render() does.
 */
void pb_item_renderer_draw(struct pb_item_renderer *r, const struct pb_item_list *list, size_t first, size_t last);
