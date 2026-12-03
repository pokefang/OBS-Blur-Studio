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

#include <obs-module.h>
#include <graphics/math-defs.h>
#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <util/threading.h>

#include <math.h>

#include "live-state.h"
#include "power-window.h"
#include "scene-items.h"

/* ------------------------------------------------------------------------- */
/* Settings keys                                                              */

#define S_TARGET "blur_target"
#define S_LAYER "layer_id"
#define S_LAYER_MISSING "layer_missing"
#define S_TYPE "blur_type"
#define S_AMOUNT "blur_amount"
#define S_ANGLE "blur_angle"
#define S_WINDOW "power_window"
/* The shape settings are PB_S_SHAPE and the rest, from power-window.h. */
#define S_INVERT "invert"
#define S_OUTLINE "outline"
#define S_OUTLINE_ALWAYS_WARNING "outline_always_warning"
#define S_OUTLINE_LIVE_INFO "outline_live_info"
/* Only shows or hides the Advanced settings; changes nothing else. */
#define S_ADVANCED "advanced"
#define S_PRESET_VIGNETTE "preset_vignette"
#define S_PRESET_SPOT "preset_spot"
#define S_RESET "reset"
/* Replaced by S_OUTLINE, read once to migrate old settings. */
#define S_LEGACY_OVERLAY "show_overlay"

#define T_(s) obs_module_text(s)

enum blur_target {
	TARGET_SELF = 0,
	TARGET_ALL = 1,
	TARGET_BELOW = 2,
};

enum blur_type {
	TYPE_GAUSSIAN = 0,
	TYPE_DIRECTIONAL = 1,
};

enum outline_mode {
	OUTLINE_ADJUSTING = 0,
	OUTLINE_ALWAYS = 1,
	OUTLINE_OFF = 2,
};

/* Must match the shader. */
#define MAX_GAUSS_TAPS 24
#define DIR_TAPS 16

/* Gaussian sigma per pixel of blur amount. Blur amount is roughly the
 * distance at which a hard edge has faded out. */
#define SIGMA_PER_PX 0.5f
/* Largest sigma, in texels, run at a given level before halving again. */
#define SIGMA_PER_LEVEL 3.0f
#define MAX_LEVELS 5

/* Outline look: a light line on a dark halo, straight alpha, linear light. */
static const struct vec4 outline_core_color = {{{0.95f, 0.95f, 0.95f, 1.0f}}};
static const struct vec4 outline_halo_color = {{{0.0f, 0.0f, 0.0f, 0.6f}}};
/* One line unit per this many pixels of the frame's shorter side, so the
 * outline looks the same on screen whenever the frame is shown fitted. */
#define OUTLINE_UNIT_DIVISOR 540.0f

/* While adjusting: how long the outline stays after the last change or after
 * the properties close, then how long it takes to fade out. */
#define OUTLINE_HOLD_NS 2000000000ULL
#define OUTLINE_FADE_NS 600000000ULL

/*
 * State shared between a filter and the property views showing it. A view
 * can outlive the filter (or the other way round), so it is reference
 * counted and reaches the filter only through a weak reference.
 */
struct pb_shared {
	volatile long refs;
	volatile long open_views;
	volatile long long closed_ns;
	obs_weak_source_t *weak_filter;
};

static struct pb_shared *shared_create(obs_source_t *filter)
{
	struct pb_shared *sh = bzalloc(sizeof(*sh));
	sh->refs = 1;
	sh->weak_filter = obs_source_get_weak_source(filter);
	return sh;
}

static void shared_addref(struct pb_shared *sh)
{
	os_atomic_inc_long(&sh->refs);
}

static void shared_release(struct pb_shared *sh)
{
	if (sh && os_atomic_dec_long(&sh->refs) == 0) {
		obs_weak_source_release(sh->weak_filter);
		bfree(sh);
	}
}

/* Called when a property view of this filter goes away. */
static void shared_view_closed(void *param)
{
	struct pb_shared *sh = param;
	/* OBS rebuilds the panel when some settings change (new panel first,
	 * then the old one goes), so only the last panel closing counts. */
	if (os_atomic_dec_long(&sh->open_views) == 0)
		sh->closed_ns = (long long)os_gettime_ns();
	shared_release(sh);
}

struct power_blur {
	obs_source_t *context;
	gs_effect_t *effect;

	gs_eparam_t *p_image;
	gs_eparam_t *p_blurred;
	gs_eparam_t *p_texel;
	gs_eparam_t *p_blur_dir;
	gs_eparam_t *p_sigma;
	gs_eparam_t *p_gauss_taps;
	struct pb_window_params p_window;
	gs_eparam_t *p_mask_mode;
	gs_eparam_t *p_outline_unit;
	gs_eparam_t *p_outline_alpha;
	gs_eparam_t *p_outline_core;
	gs_eparam_t *p_outline_halo;

	enum gs_color_format format;
	gs_texrender_t *source_tr;
	gs_texrender_t *pass_a;
	gs_texrender_t *pass_b;
	gs_texrender_t *down[MAX_LEVELS + 1];
	gs_texrender_t *up[MAX_LEVELS];

	struct pb_item_renderer items;
	struct pb_shared *shared;

	/* Last time a power window setting changed, 0 for never. */
	volatile long long changed_ns;
	bool updated_once;

	/* Settings */
	enum blur_target target;
	int64_t layer_id;
	enum blur_type type;
	float amount;
	float angle;
	bool window;
	struct pb_window win;
	bool invert;
	enum outline_mode outline;
};

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */

static void destroy_texrenders(struct power_blur *f)
{
	gs_texrender_destroy(f->source_tr);
	gs_texrender_destroy(f->pass_a);
	gs_texrender_destroy(f->pass_b);
	f->source_tr = f->pass_a = f->pass_b = NULL;
	for (size_t i = 0; i <= MAX_LEVELS; i++) {
		gs_texrender_destroy(f->down[i]);
		f->down[i] = NULL;
	}
	for (size_t i = 0; i < MAX_LEVELS; i++) {
		gs_texrender_destroy(f->up[i]);
		f->up[i] = NULL;
	}
}

static void ensure_texrenders(struct power_blur *f, enum gs_color_format format)
{
	if (f->source_tr && f->format == format)
		return;

	destroy_texrenders(f);
	f->format = format;
	f->source_tr = gs_texrender_create(format, GS_ZS_NONE);
	f->pass_a = gs_texrender_create(format, GS_ZS_NONE);
	f->pass_b = gs_texrender_create(format, GS_ZS_NONE);
	for (size_t i = 1; i <= MAX_LEVELS; i++)
		f->down[i] = gs_texrender_create(format, GS_ZS_NONE);
	for (size_t i = 0; i < MAX_LEVELS; i++)
		f->up[i] = gs_texrender_create(format, GS_ZS_NONE);
}

static inline uint32_t level_size(uint32_t size, int level)
{
	uint32_t s = size >> level;
	return s ? s : 1;
}

/*
 * Values for one blur pass. libobs clears every effect parameter when a
 * technique ends, and the OpenGL backend logs any parameter a pass uses but
 * nobody set. So each pass sets all of its parameters right before it runs.
 */
struct pass_params {
	struct vec2 texel;
	struct vec2 dir;
	float sigma;
	int taps;
};

/* Runs one full screen pass of `tech` from `src` into `tr`. Blending must be
 * off and framebuffer sRGB on before calling. */
static gs_texture_t *run_pass(struct power_blur *f, gs_texrender_t *tr, gs_texture_t *src, uint32_t cx, uint32_t cy,
			      const char *tech, enum gs_color_space space, const struct pass_params *pp)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin_with_color_space(tr, cx, cy, space))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	gs_effect_set_texture_srgb(f->p_image, src);
	gs_effect_set_vec2(f->p_texel, &pp->texel);
	gs_effect_set_vec2(f->p_blur_dir, &pp->dir);
	gs_effect_set_float(f->p_sigma, pp->sigma);
	gs_effect_set_int(f->p_gauss_taps, pp->taps);
	while (gs_effect_loop(f->effect, tech))
		gs_draw_sprite(src, 0, cx, cy);

	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

static gs_texture_t *blur_gaussian(struct power_blur *f, gs_texture_t *src, uint32_t w, uint32_t h,
				   enum gs_color_space space)
{
	float sigma = f->amount * SIGMA_PER_PX;
	int levels = 0;

	while (levels < MAX_LEVELS && sigma / (float)(1 << levels) > SIGMA_PER_LEVEL &&
	       level_size(w, levels + 1) >= 8 && level_size(h, levels + 1) >= 8)
		levels++;

	gs_texture_t *tex = src;
	struct pass_params pp = {0};

	for (int l = 1; l <= levels && tex; l++) {
		vec2_set(&pp.texel, 1.0f / (float)level_size(w, l - 1), 1.0f / (float)level_size(h, l - 1));
		tex = run_pass(f, f->down[l], tex, level_size(w, l), level_size(h, l), "Down", space, &pp);
	}
	if (!tex)
		return NULL;

	const uint32_t lw = level_size(w, levels);
	const uint32_t lh = level_size(h, levels);
	const float scale = (float)(1 << levels);

	/* The down and up passes blur a little on their own. Their variance,
	 * in full size pixels, is about 2.25 * 4^j summed over the levels, so
	 * take it out of the Gaussian to keep the total close to `sigma`. */
	float extra_var = 0.0f;
	for (int j = 0; j < levels; j++)
		extra_var += 2.25f * (float)(1 << (2 * j));
	float sigma_var = sigma * sigma - extra_var;
	const float min_sigma = 0.5f * scale;
	if (sigma_var < min_sigma * min_sigma)
		sigma_var = min_sigma * min_sigma;
	const float s = sqrtf(sigma_var) / scale;
	int taps = (int)ceilf(3.0f * s);
	if (taps < 1)
		taps = 1;
	if (taps > MAX_GAUSS_TAPS)
		taps = MAX_GAUSS_TAPS;

	pp.sigma = s;
	pp.taps = taps;

	vec2_set(&pp.dir, 1.0f / (float)lw, 0.0f);
	tex = run_pass(f, f->pass_a, tex, lw, lh, "Gaussian", space, &pp);
	if (!tex)
		return NULL;

	vec2_set(&pp.dir, 0.0f, 1.0f / (float)lh);
	tex = run_pass(f, f->pass_b, tex, lw, lh, "Gaussian", space, &pp);

	for (int l = levels - 1; l >= 0 && tex; l--) {
		vec2_set(&pp.texel, 1.0f / (float)level_size(w, l + 1), 1.0f / (float)level_size(h, l + 1));
		tex = run_pass(f, f->up[l], tex, level_size(w, l), level_size(h, l), "Up", space, &pp);
	}

	return tex;
}

static gs_texture_t *blur_directional(struct power_blur *f, gs_texture_t *src, uint32_t w, uint32_t h,
				      enum gs_color_space space)
{
	/* The line runs `amount` pixels each way from the pixel. Angle 0 is
	 * horizontal and positive angles turn clockwise on screen, the same
	 * way OBS rotates sources. */
	const float length = f->amount * 2.0f;
	const float rad = RAD(f->angle);
	const float ux = cosf(rad) / (float)w;
	const float uy = sinf(rad) / (float)h;
	const float fine = length / (float)(DIR_TAPS * DIR_TAPS);
	const float coarse = length / (float)DIR_TAPS;
	struct pass_params pp = {0};

	vec2_set(&pp.dir, ux * fine, uy * fine);
	gs_texture_t *tex = run_pass(f, f->pass_a, src, w, h, "Directional", space, &pp);
	if (!tex)
		return NULL;

	vec2_set(&pp.dir, ux * coarse, uy * coarse);
	return run_pass(f, f->pass_b, tex, w, h, "Directional", space, &pp);
}

static gs_texture_t *blur_texture(struct power_blur *f, gs_texture_t *src, uint32_t w, uint32_t h,
				  enum gs_color_space space)
{
	gs_blend_state_push();
	gs_enable_blending(false);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);

	gs_texture_t *out = (f->type == TYPE_DIRECTIONAL) ? blur_directional(f, src, w, h, space)
							   : blur_gaussian(f, src, w, h, space);

	gs_enable_framebuffer_srgb(previous);
	gs_blend_state_pop();
	return out;
}

/* Sets the power window and outline parameters for Composite and Outline. */
static void set_mask_params(struct power_blur *f, uint32_t w, uint32_t h, float outline_alpha)
{
	const float fw = (float)w;
	const float fh = (float)h;
	const float short_side = fw < fh ? fw : fh;
	float unit = short_side / OUTLINE_UNIT_DIVISOR;
	int mode = 0;

	if (f->window)
		mode = f->invert ? 2 : 1;
	if (unit < 1.0f)
		unit = 1.0f;

	pb_window_set(&f->p_window, &f->win, w, h, 0.0f, 0.0f);
	gs_effect_set_int(f->p_mask_mode, mode);
	gs_effect_set_float(f->p_outline_unit, unit);
	gs_effect_set_float(f->p_outline_alpha, outline_alpha);
	gs_effect_set_vec4(f->p_outline_core, &outline_core_color);
	gs_effect_set_vec4(f->p_outline_halo, &outline_halo_color);
}

/* Draws a technique over the current target with premultiplied blending.
 * Sets every parameter the technique reads, since a previous technique
 * leaves them all cleared. */
static void draw_output(struct power_blur *f, const char *tech, gs_texture_t *sharp, gs_texture_t *soft, uint32_t w,
			uint32_t h, float outline_alpha)
{
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);

	set_mask_params(f, w, h, outline_alpha);
	gs_effect_set_texture_srgb(f->p_image, sharp);
	gs_effect_set_texture_srgb(f->p_blurred, soft ? soft : sharp);

	while (gs_effect_loop(f->effect, tech))
		gs_draw_sprite(sharp, 0, w, h);

	gs_enable_framebuffer_srgb(previous);
	gs_blend_state_pop();
}

/* How visible the setup outline is right now, 0 to 1. */
static float outline_visibility(const struct power_blur *f, obs_source_t *parent)
{
	if (!f->window || f->outline == OUTLINE_OFF)
		return 0.0f;
	if (f->outline == OUTLINE_ALWAYS)
		return 1.0f;

	/* Never on a live picture. A source that is only in the Studio Mode
	 * preview (or not shown in Program at all) is not live. */
	if (pb_live_state_active() && obs_source_active(parent))
		return 0.0f;

	/* Only after a real change: an open settings window alone does not
	 * count as adjusting. It fades after a short pause and goes the
	 * moment the settings close. */
	long long last = f->changed_ns;
	if (last <= 0)
		return 0.0f;
	if (f->shared->closed_ns >= last)
		return 0.0f;

	uint64_t now = os_gettime_ns();
	if (now <= (uint64_t)last)
		return 1.0f;
	uint64_t age = now - (uint64_t)last;
	if (age <= OUTLINE_HOLD_NS)
		return 1.0f;
	if (age >= OUTLINE_HOLD_NS + OUTLINE_FADE_NS)
		return 0.0f;
	return 1.0f - (float)(age - OUTLINE_HOLD_NS) / (float)OUTLINE_FADE_NS;
}

/* Renders the filter's input (the source, or the whole scene) to a texture. */
static gs_texture_t *render_input(struct power_blur *f, uint32_t w, uint32_t h, enum gs_color_format format,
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

/* Renders scene items [0, split) to a texture, as the scene would. */
static gs_texture_t *render_layers(struct power_blur *f, const struct pb_item_list *list, size_t split, uint32_t w,
				   uint32_t h, enum gs_color_space space)
{
	gs_texrender_reset(f->source_tr);
	if (!gs_texrender_begin_with_color_space(f->source_tr, w, h, space))
		return NULL;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);

	gs_blend_state_push();
	gs_reset_blend_state();
	pb_item_renderer_draw(&f->items, list, 0, split);
	gs_blend_state_pop();

	gs_texrender_end(f->source_tr);
	return gs_texrender_get_texture(f->source_tr);
}

static const enum gs_color_space supported_spaces[] = {
	GS_CS_SRGB,
	GS_CS_SRGB_16F,
	GS_CS_709_EXTENDED,
};

/* ------------------------------------------------------------------------- */
/* obs_source_info callbacks                                                  */

static const char *pb_get_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return T_("PowerBlur");
}

/* The settings that move or reshape the power window. */
struct window_state {
	bool window;
	enum pb_window_shape shape;
	float values[10];
	bool invert;
	int target;
	int type;
	int64_t layer_id;
};

static void get_window_state(const struct power_blur *f, struct window_state *ws)
{
	memset(ws, 0, sizeof(*ws));
	ws->window = f->window;
	ws->shape = f->win.shape;
	ws->values[0] = f->win.center_x;
	ws->values[1] = f->win.center_y;
	ws->values[2] = f->win.width;
	ws->values[3] = f->win.height;
	ws->values[4] = f->win.rotation;
	ws->values[5] = f->win.roundness;
	ws->values[6] = f->win.feather_in;
	ws->values[7] = f->win.feather_out;
	ws->invert = f->invert;
	/* Blur settings count as adjusting too. */
	ws->values[8] = f->amount;
	ws->values[9] = f->angle;
	ws->target = (int)f->target;
	ws->type = (int)f->type;
	ws->layer_id = f->layer_id;
}

static void pb_update(void *data, obs_data_t *settings)
{
	struct power_blur *f = data;
	struct window_state before, after;
	get_window_state(f, &before);

	f->target = (enum blur_target)obs_data_get_int(settings, S_TARGET);
	f->layer_id = (int64_t)obs_data_get_int(settings, S_LAYER);
	f->type = (enum blur_type)obs_data_get_int(settings, S_TYPE);
	f->amount = (float)obs_data_get_double(settings, S_AMOUNT);
	f->angle = (float)obs_data_get_double(settings, S_ANGLE);
	f->window = obs_data_get_bool(settings, S_WINDOW);
	pb_window_read(&f->win, settings);
	f->invert = obs_data_get_bool(settings, S_INVERT);
	f->outline = (enum outline_mode)obs_data_get_int(settings, S_OUTLINE);

	/* Show the outline after any window or blur change, but not for the
	 * first update, which only loads saved settings. */
	get_window_state(f, &after);
	if (f->updated_once && memcmp(&before, &after, sizeof(before)) != 0)
		f->changed_ns = (long long)os_gettime_ns();
	f->updated_once = true;
}

static void pb_destroy(void *data)
{
	struct power_blur *f = data;

	obs_enter_graphics();
	destroy_texrenders(f);
	pb_item_renderer_free(&f->items);
	gs_effect_destroy(f->effect);
	obs_leave_graphics();

	shared_release(f->shared);
	bfree(f);
}

static void *pb_create(obs_data_t *settings, obs_source_t *context)
{
	struct power_blur *f = bzalloc(sizeof(*f));
	f->context = context;
	f->shared = shared_create(context);
	pb_item_renderer_init(&f->items);

	/* Older settings had a "Show mask overlay" checkbox that always drew. */
	if (obs_data_has_user_value(settings, S_LEGACY_OVERLAY)) {
		if (!obs_data_has_user_value(settings, S_OUTLINE))
			obs_data_set_int(settings, S_OUTLINE,
					 obs_data_get_bool(settings, S_LEGACY_OVERLAY) ? OUTLINE_ALWAYS
										   : OUTLINE_ADJUSTING);
		obs_data_erase(settings, S_LEGACY_OVERLAY);
	}

	char *path = obs_module_file("effects/power-blur.effect");
	char *errors = NULL;

	obs_enter_graphics();
	f->effect = path ? gs_effect_create_from_file(path, &errors) : NULL;
	obs_leave_graphics();

	if (!f->effect) {
		blog(LOG_ERROR, "[fang-effects] Could not load %s: %s", path ? path : "(missing path)",
		     errors ? errors : "unknown error");
		bfree(errors);
		bfree(path);
		pb_destroy(f);
		return NULL;
	}
	bfree(errors);
	bfree(path);

#define GET_PARAM(field, name) f->field = gs_effect_get_param_by_name(f->effect, name)
	GET_PARAM(p_image, "image");
	GET_PARAM(p_blurred, "blurred");
	GET_PARAM(p_texel, "texel");
	GET_PARAM(p_blur_dir, "blur_dir");
	GET_PARAM(p_sigma, "sigma");
	GET_PARAM(p_gauss_taps, "gauss_taps");
	pb_window_params_init(&f->p_window, f->effect);
	GET_PARAM(p_mask_mode, "mask_mode");
	GET_PARAM(p_outline_unit, "outline_unit");
	GET_PARAM(p_outline_alpha, "outline_alpha");
	GET_PARAM(p_outline_core, "outline_core");
	GET_PARAM(p_outline_halo, "outline_halo");
#undef GET_PARAM

	pb_update(f, settings);
	return f;
}

static void pb_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct power_blur *f = data;

	obs_source_t *target = obs_filter_get_target(f->context);
	obs_source_t *parent = obs_filter_get_parent(f->context);
	if (!target || !parent) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	const bool blur = f->amount >= 0.25f;
	const float outline = outline_visibility(f, parent);
	if (!blur && outline <= 0.0f) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	obs_scene_t *scene = obs_group_or_scene_from_source(parent);
	enum blur_target mode = f->target;
	if (!scene || mode > TARGET_BELOW)
		mode = TARGET_SELF;

	struct pb_item_list list;
	long long split = -1;
	da_init(list.items);

	if (mode == TARGET_BELOW) {
		pb_item_list_capture(&list, scene);
		split = pb_item_list_find(&list, f->layer_id);
		if (split < 0) {
			/* Layer gone or not chosen yet: blur the whole scene. */
			pb_item_list_release(&list);
			mode = TARGET_ALL;
		}
	}

	const enum gs_color_space space =
		obs_source_get_color_space(target, OBS_COUNTOF(supported_spaces), supported_spaces);
	const enum gs_color_format format = gs_get_format_from_space(space);

	uint32_t w, h;
	if (mode == TARGET_BELOW) {
		w = obs_source_get_base_width(parent);
		h = obs_source_get_base_height(parent);
	} else {
		w = obs_source_get_base_width(target);
		h = obs_source_get_base_height(target);
	}

	if (!w || !h) {
		if (mode == TARGET_BELOW)
			pb_item_list_release(&list);
		obs_source_skip_video_filter(f->context);
		return;
	}

	ensure_texrenders(f, format);

	gs_texture_t *sharp;
	if (mode == TARGET_BELOW) {
		pb_item_renderer_sync(&f->items, &list);
		sharp = render_layers(f, &list, (size_t)split, w, h, space);
	} else {
		sharp = render_input(f, w, h, format, space);
	}

	if (sharp) {
		/* Each pass sets its own parameters (see struct pass_params),
		 * including the window parameters in draw_output(). */
		gs_texture_t *soft = blur ? blur_texture(f, sharp, w, h, space) : NULL;
		if (!soft)
			soft = sharp;

		draw_output(f, "Composite", sharp, soft, w, h, outline);

		if (mode == TARGET_BELOW) {
			/* The chosen layer and everything above it, drawn
			 * straight into the output so blend modes still see
			 * the layers beneath them. */
			gs_blend_state_push();
			gs_reset_blend_state();
			pb_item_renderer_draw(&f->items, &list, (size_t)split, list.items.num);
			gs_blend_state_pop();
		}

		if (outline > 0.0f)
			draw_output(f, "Outline", sharp, NULL, w, h, outline);
	}

	if (mode == TARGET_BELOW)
		pb_item_list_release(&list);
}

static enum gs_color_space pb_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct power_blur *f = data;

	obs_source_t *target = obs_filter_get_target(f->context);
	if (!target)
		return GS_CS_SRGB;
	return obs_source_get_color_space(target, OBS_COUNTOF(supported_spaces), supported_spaces);
}

/* ------------------------------------------------------------------------- */
/* Properties                                                                 */

/* The filter a property view belongs to, with a reference, or NULL. */
static obs_source_t *props_filter(obs_properties_t *props)
{
	struct pb_shared *sh = obs_properties_get_param(props);
	return sh ? obs_weak_source_get_source(sh->weak_filter) : NULL;
}

static obs_scene_t *filter_parent_scene(obs_source_t *filter)
{
	obs_source_t *parent = filter ? obs_filter_get_parent(filter) : NULL;
	return parent ? obs_group_or_scene_from_source(parent) : NULL;
}

static bool refresh_visibility(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	obs_source_t *filter = props_filter(props);
	obs_scene_t *scene = filter_parent_scene(filter);
	const bool below = scene && obs_data_get_int(settings, S_TARGET) == TARGET_BELOW;
	const int64_t layer = (int64_t)obs_data_get_int(settings, S_LAYER);
	/* obs_scene_find_sceneitem_by_id returns a borrowed pointer. */
	const bool missing = below && layer > 0 && !obs_scene_find_sceneitem_by_id(scene, layer);
	const long long outline = obs_data_get_int(settings, S_OUTLINE);
	const bool window = obs_data_get_bool(settings, S_WINDOW);
	const bool advanced = obs_data_get_bool(settings, S_ADVANCED);

	obs_property_set_visible(obs_properties_get(props, S_LAYER), below);
	obs_property_set_visible(obs_properties_get(props, S_LAYER_MISSING), missing);
	obs_property_set_visible(obs_properties_get(props, S_ANGLE),
				 obs_data_get_int(settings, S_TYPE) == TYPE_DIRECTIONAL);

	/* The window's settings show only while it is on; the advanced ones
	 * only while Advanced is ticked too. Everything in Advanced is about
	 * the window, so Advanced goes when the window is off. */
	pb_window_refresh(props, settings, window);
	obs_property_set_visible(obs_properties_get(props, S_INVERT), window);
	obs_property_set_visible(obs_properties_get(props, S_ADVANCED), window);
	const bool adv = window && advanced;
	obs_property_set_visible(obs_properties_get(props, PB_S_ROTATION), adv);
	obs_property_set_visible(obs_properties_get(props, PB_S_FEATHER_IN), adv);
	if (!adv)
		obs_property_set_visible(obs_properties_get(props, PB_S_ROUNDNESS), false);
	obs_property_set_visible(obs_properties_get(props, S_OUTLINE), adv);
	/* These two stay out of Advanced: they say what is on screen. */
	obs_property_set_visible(obs_properties_get(props, S_OUTLINE_ALWAYS_WARNING),
				 window && outline == OUTLINE_ALWAYS);
	obs_property_set_visible(obs_properties_get(props, S_OUTLINE_LIVE_INFO),
				 window && outline == OUTLINE_ADJUSTING && pb_live_state_active());

	obs_source_release(filter);
	return true;
}

/* Presets. Each sets some settings on the filter, updates it (which shows
 * the outline, as any change does) and refreshes the settings view. */
static bool apply_preset(obs_properties_t *props, struct power_blur *f, void (*set)(obs_data_t *settings))
{
	if (!f)
		return false;
	obs_data_t *settings = obs_source_get_settings(f->context);
	set(settings);
	refresh_visibility(props, NULL, settings);
	obs_source_update(f->context, NULL);
	obs_data_release(settings);
	return true;
}

static void set_window(obs_data_t *s, bool invert, double w, double h, double feather_out)
{
	obs_data_set_bool(s, S_WINDOW, true);
	obs_data_set_int(s, PB_S_SHAPE, PB_SHAPE_ELLIPSE);
	obs_data_set_double(s, PB_S_CENTER_X, 50.0);
	obs_data_set_double(s, PB_S_CENTER_Y, 50.0);
	obs_data_set_double(s, PB_S_WIDTH, w);
	obs_data_set_double(s, PB_S_HEIGHT, h);
	obs_data_set_double(s, PB_S_ROTATION, 0.0);
	obs_data_set_double(s, PB_S_FEATHER_IN, 0.0);
	obs_data_set_double(s, PB_S_FEATHER_OUT, feather_out);
	obs_data_set_bool(s, S_INVERT, invert);
}

/* An oval most of the frame across, sharp inside, blurring softly towards
 * the edges. The blur type and amount stay as they are. */
static void set_vignette(obs_data_t *s)
{
	set_window(s, true, 90.0, 90.0, 25.0);
}

/* A small circle in the middle (on a 16:9 frame), blurred inside. */
static void set_spot(obs_data_t *s)
{
	set_window(s, false, 20.0, 35.0, 3.0);
}

/* Everything back to its default except where the blur goes (target and
 * layer) and whether Advanced is shown. */
static void set_reset(obs_data_t *s)
{
	static const char *keys[] = {S_TYPE,          S_AMOUNT,      S_ANGLE,       S_WINDOW,         PB_S_SHAPE,
				     PB_S_CENTER_X,   PB_S_CENTER_Y, PB_S_WIDTH,    PB_S_HEIGHT,      PB_S_ROTATION,
				     PB_S_ROUNDNESS,  PB_S_FEATHER_IN, PB_S_FEATHER_OUT, S_INVERT,     S_OUTLINE};
	for (size_t i = 0; i < OBS_COUNTOF(keys); i++)
		obs_data_unset_user_value(s, keys[i]);
}

static bool vignette_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(p);
	return apply_preset(props, data, set_vignette);
}

static bool spot_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(p);
	return apply_preset(props, data, set_spot);
}

static bool reset_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(p);
	return apply_preset(props, data, set_reset);
}

struct layer_list_ctx {
	DARRAY(obs_sceneitem_t *) items;
};

static bool collect_layer(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct layer_list_ctx *ctx = param;
	obs_sceneitem_addref(item);
	da_push_back(ctx->items, &item);
	return true;
}

static void fill_layer_list(obs_property_t *list, obs_scene_t *scene)
{
	obs_property_list_add_int(list, T_("PowerBlur.Layer.None"), 0);
	if (!scene)
		return;

	struct layer_list_ctx ctx;
	da_init(ctx.items);
	obs_scene_enum_items(scene, collect_layer, &ctx);

	/* libobs lists bottom first. The Sources dock shows top first. */
	for (size_t i = ctx.items.num; i > 0; i--) {
		obs_sceneitem_t *item = ctx.items.array[i - 1];
		const char *name = obs_source_get_name(obs_sceneitem_get_source(item));
		obs_property_list_add_int(list, name ? name : "", (long long)obs_sceneitem_get_id(item));
		obs_sceneitem_release(item);
	}
	da_free(ctx.items);
}

static obs_properties_t *pb_properties(void *data)
{
	struct power_blur *f = data;
	obs_properties_t *props = obs_properties_create();

	/* Count open views so While adjusting can show the outline while the
	 * filter's settings are on screen. */
	if (f) {
		shared_addref(f->shared);
		os_atomic_inc_long(&f->shared->open_views);
		obs_properties_set_param(props, f->shared, shared_view_closed);
	}

	obs_scene_t *scene = f ? filter_parent_scene(f->context) : NULL;
	obs_property_t *p;

	/* Where the blur goes. */
	p = obs_properties_add_list(props, S_TARGET, T_("PowerBlur.Target"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("PowerBlur.Target.Self"), TARGET_SELF);
	obs_property_list_add_int(p, T_("PowerBlur.Target.AllLayers"), TARGET_ALL);
	obs_property_list_add_int(p, T_("PowerBlur.Target.LayersBelow"), TARGET_BELOW);
	obs_property_set_long_description(p, T_("PowerBlur.Target.Description"));
	if (f && !scene) {
		/* Only scenes and groups have layers. */
		obs_property_list_item_disable(p, TARGET_ALL, true);
		obs_property_list_item_disable(p, TARGET_BELOW, true);
	}
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_list(props, S_LAYER, T_("PowerBlur.Layer"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_set_long_description(p, T_("PowerBlur.Layer.Description"));
	fill_layer_list(p, scene);
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_text(props, S_LAYER_MISSING, T_("PowerBlur.Layer.Missing"), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, OBS_TEXT_INFO_WARNING);

	/* How much, then what kind. */
	p = obs_properties_add_float_slider(props, S_AMOUNT, T_("PowerBlur.Amount"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	obs_property_set_long_description(p, T_("PowerBlur.Amount.Description"));

	p = obs_properties_add_list(props, S_TYPE, T_("PowerBlur.Type"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("PowerBlur.Type.Gaussian"), TYPE_GAUSSIAN);
	obs_property_list_add_int(p, T_("PowerBlur.Type.Directional"), TYPE_DIRECTIONAL);
	obs_property_set_long_description(p, T_("PowerBlur.Type.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_float_slider(props, S_ANGLE, T_("PowerBlur.Angle"), 0.0, 360.0, 1.0);
	obs_property_float_set_suffix(p, "°");

	/* Quick starts for the power window. */
	p = obs_properties_add_button2(props, S_PRESET_VIGNETTE, T_("PowerBlur.Preset.Vignette"), vignette_clicked, f);
	obs_property_set_long_description(p, T_("PowerBlur.Preset.Vignette.Description"));
	p = obs_properties_add_button2(props, S_PRESET_SPOT, T_("PowerBlur.Preset.Spot"), spot_clicked, f);
	obs_property_set_long_description(p, T_("PowerBlur.Preset.Spot.Description"));

	/* Power window, a checkable group: unchecked blurs the whole frame, and
	 * its settings hide. */
	obs_properties_t *win = obs_properties_create();
	pb_window_add_properties(win);
	obs_property_set_modified_callback(obs_properties_get(win, PB_S_SHAPE), refresh_visibility);
	/* Invert right after the shape: it decides what the shape means. */
	p = obs_properties_add_bool(win, S_INVERT, T_("PowerBlur.Invert"));
	obs_property_set_long_description(p, T_("PowerBlur.Invert.Description"));
	p = obs_properties_add_text(win, S_OUTLINE_ALWAYS_WARNING, T_("PowerBlur.Outline.AlwaysWarning"), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, OBS_TEXT_INFO_WARNING);
	p = obs_properties_add_text(win, S_OUTLINE_LIVE_INFO, T_("PowerBlur.Outline.LiveInfo"), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, OBS_TEXT_INFO_NORMAL);

	p = obs_properties_add_group(props, S_WINDOW, T_("PowerBlur.Window"), OBS_GROUP_CHECKABLE, win);
	obs_property_set_long_description(p, T_("PowerBlur.Window.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	/* Advanced, a checkable group that only shows or hides what is in it:
	 * the settings keep working either way. */
	obs_properties_t *adv = obs_properties_create();
	pb_window_add_advanced(adv);
	p = obs_properties_add_list(adv, S_OUTLINE, T_("PowerBlur.Outline"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("PowerBlur.Outline.Adjusting"), OUTLINE_ADJUSTING);
	obs_property_list_add_int(p, T_("PowerBlur.Outline.Always"), OUTLINE_ALWAYS);
	obs_property_list_add_int(p, T_("PowerBlur.Outline.Off"), OUTLINE_OFF);
	obs_property_set_long_description(p, T_("PowerBlur.Outline.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);
	p = obs_properties_add_group(props, S_ADVANCED, T_("Advanced"), OBS_GROUP_CHECKABLE, adv);
	obs_property_set_long_description(p, T_("Advanced.Description"));
	obs_property_set_modified_callback(p, refresh_visibility);

	p = obs_properties_add_button2(props, S_RESET, T_("PowerBlur.Reset"), reset_clicked, f);
	obs_property_set_long_description(p, T_("PowerBlur.Reset.Description"));

	return props;
}

static void pb_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_TARGET, TARGET_SELF);
	obs_data_set_default_int(settings, S_LAYER, 0);
	obs_data_set_default_int(settings, S_TYPE, TYPE_GAUSSIAN);
	obs_data_set_default_double(settings, S_AMOUNT, 20.0);
	obs_data_set_default_double(settings, S_ANGLE, 0.0);
	obs_data_set_default_bool(settings, S_WINDOW, false);
	obs_data_set_default_int(settings, PB_S_SHAPE, PB_SHAPE_RECTANGLE);
	obs_data_set_default_double(settings, PB_S_CENTER_X, 50.0);
	obs_data_set_default_double(settings, PB_S_CENTER_Y, 50.0);
	obs_data_set_default_double(settings, PB_S_WIDTH, 50.0);
	obs_data_set_default_double(settings, PB_S_HEIGHT, 50.0);
	obs_data_set_default_double(settings, PB_S_ROTATION, 0.0);
	obs_data_set_default_double(settings, PB_S_ROUNDNESS, 0.0);
	obs_data_set_default_double(settings, PB_S_FEATHER_IN, 0.0);
	obs_data_set_default_double(settings, PB_S_FEATHER_OUT, 5.0);
	obs_data_set_default_bool(settings, S_INVERT, false);
	obs_data_set_default_int(settings, S_OUTLINE, OUTLINE_ADJUSTING);
	obs_data_set_default_bool(settings, S_ADVANCED, false);
}

/* Compatibility: OBS saves a filter by its id and its settings by key, so
 * the id "power_blur_filter" and the setting keys never change, or scenes
 * saved with earlier versions would lose the filter or its settings. */
struct obs_source_info power_blur_filter = {
	.id = "power_blur_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = pb_get_name,
	.create = pb_create,
	.destroy = pb_destroy,
	.update = pb_update,
	.video_render = pb_render,
	.get_properties = pb_properties,
	.get_defaults = pb_defaults,
	.video_get_color_space = pb_get_color_space,
};
