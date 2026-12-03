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

#include "frame-delay.h"

#include <stdio.h>
#include <stdlib.h>

/* Automatic: skip the first WARMUP mattes (a model that just loaded runs
 * slow at first), watch SETTLE_FRAMES, then take the age nearly all of them
 * reach. */
#define WARMUP 30
#define SETTLE_FRAMES 30
#define SETTLE_SHARE 0.9
/* Then go up a frame when more than this many of WINDOW frames have no
 * matte for the held back frame. */
#define WINDOW 60
#define MISS_LIMIT 6
/* Before the first matte, start from this. */
#define START_FRAMES 2

void pb_delay_init(struct pb_frame_delay *d)
{
	memset(d, 0, sizeof(*d));
	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi) && ovi.fps_num)
		d->interval = (uint64_t)ovi.fps_den * 1000000000ULL / ovi.fps_num;
	else
		d->interval = 1000000000ULL / 30ULL;
	d->frames = START_FRAMES;
}

void pb_delay_free(struct pb_frame_delay *d)
{
	for (int i = 0; i < PB_DELAY_RING; i++) {
		gs_texture_destroy(d->tex[i]);
		d->tex[i] = NULL;
		d->time[i] = 0;
	}
}

void pb_delay_reset(struct pb_frame_delay *d, int manual_frames)
{
	for (int i = 0; i < PB_DELAY_RING; i++)
		d->time[i] = 0;
	d->manual = manual_frames < 0 ? 0 : (manual_frames > PB_DELAY_MAX ? PB_DELAY_MAX : manual_frames);
	d->frames = d->manual ? d->manual : START_FRAMES;
	d->seen = 0;
	d->window = 0;
	d->misses = 0;
}

static bool ensure(struct pb_frame_delay *d, uint32_t w, uint32_t h, enum gs_color_format format)
{
	if (d->tex[0] && d->w == w && d->h == h && d->format == format)
		return true;
	pb_delay_free(d);
	pb_delay_reset(d, d->manual);
	d->w = w;
	d->h = h;
	d->format = format;
	for (int i = 0; i < PB_DELAY_RING; i++) {
		d->tex[i] = gs_texture_create(w, h, format, 1, NULL, GS_RENDER_TARGET);
		if (!d->tex[i]) {
			pb_delay_free(d);
			return false;
		}
	}
	return true;
}

gs_texture_t *pb_delay_push(struct pb_frame_delay *d, gs_texture_t *input, uint32_t w, uint32_t h,
			    enum gs_color_format format, uint64_t t, uint64_t *time)
{
	if (!ensure(d, w, h, format))
		return NULL;

	/* Once per video frame: another render of the same frame (a second
	 * view of the source) shows what the first one stored. */
	bool stored = false;
	for (int i = 0; i < PB_DELAY_RING; i++)
		stored = stored || d->time[i] == t;
	if (!stored) {
		gs_copy_texture(d->tex[d->next], input);
		d->time[d->next] = t;
		d->next = (d->next + 1) % PB_DELAY_RING;
	}

	/* The frame taken the delay before t. While the ring fills, or after
	 * a gap in rendering, the oldest one not older than that, so nothing
	 * stale ever shows and the delay builds up instead of jumping. */
	const uint64_t want = t > (uint64_t)d->frames * d->interval ? t - (uint64_t)d->frames * d->interval : 0;
	const uint64_t from = want > d->interval / 2 ? want - d->interval / 2 : 0;
	int best = -1;
	for (int i = 0; i < PB_DELAY_RING; i++) {
		if (!d->time[i] || d->time[i] > t || d->time[i] < from)
			continue;
		if (best < 0 || d->time[i] < d->time[best])
			best = i;
	}
	if (best < 0)
		return NULL;
	*time = d->time[best];
	return d->tex[best];
}

static int cmp_int(const void *a, const void *b)
{
	return *(const int *)a - *(const int *)b;
}

void pb_delay_observe(struct pb_frame_delay *d, uint64_t t, uint64_t matte_time, uint64_t shown_time,
		      uint64_t found_time)
{
	if (d->manual || !matte_time || t < matte_time)
		return;
	const int age = (int)((t - matte_time + d->interval / 2) / d->interval);

	if (d->seen < WARMUP) {
		d->seen++;
		return;
	}
	if (d->seen < WARMUP + SETTLE_FRAMES) {
		d->ages[d->seen++ - WARMUP] = age;
		if (d->seen == WARMUP + SETTLE_FRAMES) {
			int sorted[SETTLE_FRAMES];
			memcpy(sorted, d->ages, sizeof(sorted));
			qsort(sorted, SETTLE_FRAMES, sizeof(int), cmp_int);
			int f = sorted[(int)(SETTLE_SHARE * (SETTLE_FRAMES - 1))];
			d->frames = f < 1 ? 1 : (f > PB_DELAY_MAX ? PB_DELAY_MAX : f);
			d->window = d->misses = 0;
			blog(LOG_INFO, "[fang-effects] Holding the picture back %d frames to line it up with the matte",
			     d->frames);
		}
		return;
	}

	/* A miss: the held back frame's matte is not there yet because every
	 * matte so far is older. (A frame the model skipped while busy never
	 * gets one; holding back more would not help, so it does not count.) */
	(void)found_time;
	const bool miss = matte_time + d->interval / 2 < shown_time;
	d->misses += miss;
	if (++d->window < WINDOW)
		return;
	if (d->misses > MISS_LIMIT && d->frames < PB_DELAY_MAX) {
		d->frames++;
		blog(LOG_INFO, "[fang-effects] Holding the picture back %d frames to line it up with the matte", d->frames);
	}
	d->window = d->misses = 0;
}

int pb_delay_frames(const struct pb_frame_delay *d)
{
	return d->frames;
}

float pb_delay_ms(const struct pb_frame_delay *d)
{
	return (float)d->frames * (float)d->interval / 1e6f;
}

void pb_delay_add_properties(obs_properties_t *props, obs_properties_t *frames_props, const struct pb_frame_delay *d,
			     const char *key_on, const char *key_frames, const char *key_status,
			     obs_property_modified_t modified)
{
	obs_property_t *p = obs_properties_add_bool(props, key_on, obs_module_text("Delay.LineUp"));
	obs_property_set_long_description(p, obs_module_text("Delay.LineUp.Description"));
	obs_property_set_modified_callback(p, modified);

	char status[256];
	if (d) {
		const float ms = pb_delay_ms(d);
		snprintf(status, sizeof(status), obs_module_text("Delay.Status"), ms, pb_delay_frames(d), ms);
	} else {
		snprintf(status, sizeof(status), "%s", obs_module_text("Delay.Status.Unknown"));
	}
	obs_properties_add_text(props, key_status, status, OBS_TEXT_INFO);

	p = obs_properties_add_list(frames_props, key_frames, obs_module_text("Delay.Frames"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Delay.Frames.Auto"), 0);
	for (int i = 1; i <= PB_DELAY_MAX; i++) {
		char name[64];
		snprintf(name, sizeof(name), obs_module_text(i == 1 ? "Delay.Frames.One" : "Delay.Frames.Many"), i);
		obs_property_list_add_int(p, name, i);
	}
	obs_property_set_long_description(p, obs_module_text("Delay.Frames.Description"));
}

void pb_delay_refresh(obs_properties_t *props, obs_data_t *settings, const char *key_on, const char *key_frames,
		      const char *key_status, bool show_frames)
{
	const bool on = obs_data_get_bool(settings, key_on);
	obs_property_set_visible(obs_properties_get(props, key_frames), on && show_frames);
	obs_property_set_visible(obs_properties_get(props, key_status), on);
}
