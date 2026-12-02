/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "depth-post.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Percentiles that set the normalized range. */
#define RANGE_LO_PCT 0.02f
#define RANGE_HI_PCT 0.98f
/* Every rate below is per 1/30 s and is scaled to the time between maps
 * (see step_rate). */
#define RATE_HZ 30.0f
/* How fast the range follows a new frame. */
#define RANGE_RATE 0.15f
/* A pixel that moves more than this follows at FAST_RATE at least. */
#define MOTION_STEP 0.2f
#define FAST_RATE 0.75f
/* Auto focus: how fast it follows, and the regions it reads. */
#define FOCUS_RATE 0.2f
#define CENTER_BOX 0.2f
#define NEAREST_PCT 0.05f
/* Every SAMPLE_STEP pixel on each axis feeds the percentiles. */
#define SAMPLE_STEP 4

/* A rate set per 1/30 s, for a step of `seconds`: the same exponential
 * decay over the same time, however many maps fall in it. */
static float step_rate(float rate, float seconds)
{
	if (rate >= 1.0f)
		return 1.0f;
	const float steps = seconds * RATE_HZ;
	return 1.0f - powf(1.0f - rate, steps);
}

static int cmp_float(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;
	return (x > y) - (x < y);
}

static float percentile(float *v, size_t n, float pct)
{
	if (!n)
		return 0.0f;
	qsort(v, n, sizeof(float), cmp_float);
	size_t i = (size_t)(pct * (float)(n - 1) + 0.5f);
	return v[i < n ? i : n - 1];
}

void pb_depth_post_init(struct pb_depth_post *p, uint32_t width, uint32_t height)
{
	memset(p, 0, sizeof(*p));
	p->width = width;
	p->height = height;
	p->depth = calloc((size_t)width * height, sizeof(float));
	p->samples = calloc((size_t)width * height, sizeof(float));
}

void pb_depth_post_free(struct pb_depth_post *p)
{
	free(p->depth);
	free(p->samples);
	memset(p, 0, sizeof(*p));
}

static float auto_focus(struct pb_depth_post *p, enum pb_focus_mode mode)
{
	const uint32_t w = p->width, h = p->height;
	size_t n = 0;

	if (mode == PB_FOCUS_CENTER) {
		const uint32_t bw = (uint32_t)((float)w * CENTER_BOX), bh = (uint32_t)((float)h * CENTER_BOX);
		const uint32_t x0 = (w - bw) / 2, y0 = (h - bh) / 2;
		for (uint32_t y = y0; y < y0 + bh; y++)
			for (uint32_t x = x0; x < x0 + bw; x++)
				p->samples[n++] = p->depth[(size_t)y * w + x];
		return percentile(p->samples, n, 0.5f);
	}

	/* Nearest subject: a low percentile over the frame, leaving out a thin
	 * border where the model is least sure. */
	const uint32_t mx = w / 20, my = h / 20;
	for (uint32_t y = my; y < h - my; y += 2)
		for (uint32_t x = mx; x < w - mx; x += 2)
			p->samples[n++] = p->depth[(size_t)y * w + x];
	return percentile(p->samples, n, NEAREST_PCT);
}

float pb_depth_post_process(struct pb_depth_post *p, const float *disparity, float smoothing, enum pb_focus_mode mode,
			    float seconds)
{
	/* Between a 60th of a second and one second: a pause (source hidden)
	 * should not count as many steps of catching up at once. */
	seconds = seconds < 1.0f / 60.0f ? 1.0f / 60.0f : (seconds > 1.0f ? 1.0f : seconds);
	const uint32_t w = p->width, h = p->height;
	const size_t count = (size_t)w * h;

	size_t n = 0;
	for (uint32_t y = 0; y < h; y += SAMPLE_STEP)
		for (uint32_t x = 0; x < w; x += SAMPLE_STEP)
			p->samples[n++] = disparity[(size_t)y * w + x];
	float lo = percentile(p->samples, n, RANGE_LO_PCT);
	/* percentile() sorted the samples, so read the high one directly. */
	float hi = p->samples[(size_t)(RANGE_HI_PCT * (float)(n - 1) + 0.5f)];

	if (!p->primed) {
		p->lo = lo;
		p->hi = hi;
	} else {
		const float r = step_rate(RANGE_RATE, seconds);
		p->lo += (lo - p->lo) * r;
		p->hi += (hi - p->hi) * r;
	}

	const float span = p->hi - p->lo;
	const float inv = span > 1e-6f ? 1.0f / span : 0.0f;
	if (smoothing < 0.0f)
		smoothing = 0.0f;
	if (smoothing > 1.0f)
		smoothing = 1.0f;
	const float rate = step_rate(1.0f - 0.9f * smoothing, seconds);
	const float fast = step_rate(FAST_RATE, seconds);

	for (size_t i = 0; i < count; i++) {
		float near = (disparity[i] - p->lo) * inv;
		near = near < 0.0f ? 0.0f : (near > 1.0f ? 1.0f : near);
		const float d = 1.0f - near;

		if (!p->primed) {
			p->depth[i] = d;
		} else {
			const float diff = d - p->depth[i];
			const float r = fabsf(diff) > MOTION_STEP && rate < fast ? fast : rate;
			p->depth[i] += diff * r;
		}
	}
	p->primed = true;

	if (mode == PB_FOCUS_MANUAL) {
		p->focus_primed = false;
		return -1.0f;
	}

	const float f = auto_focus(p, mode);
	if (!p->focus_primed)
		p->focus = f;
	else
		p->focus += (f - p->focus) * step_rate(FOCUS_RATE, seconds);
	p->focus_primed = true;
	return p->focus;
}
