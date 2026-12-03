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

#include "subject-lock.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Matte level that counts as part of a region. */
#define REGION_LEVEL 0.4f
/* Kept regions reach this far past their edge (matte pixels), so their
 * soft edges and a frame of movement stay in. */
#define KEEP_REACH 6
/* Softness of the keep edge, matte pixels. */
#define KEEP_SOFT 2
/* Matte at least this strong last frame was already there: newly keeping
 * it fades in rather than showing at once. */
#define SEEN_LEVEL 0.5f
/* Fade times, seconds. */
#define FADE_IN 0.2f
#define FADE_OUT 0.2f
/* After the tracker last saw the person, the zone holds this long, then
 * relaxes to the whole frame over RELAX_S. */
#define HOLD_S 0.5f
#define RELAX_S 1.5f
/* Zone room past the person's outline and its soft falloff, as fractions
 * of the upper body width, at margin 1. Below the middle of the upper body
 * the zone widens by ZONE_SPREAD per row, since shoulders and arms reach
 * past the box Vision draws. The tracker runs a frame or two behind the
 * matte, so all of this leaves room for the person to move meanwhile. */
#define ZONE_ROOM 0.35f
#define ZONE_FALL 0.30f
#define ZONE_SPREAD 0.8f
/* Limbs from the pose, as a fraction of the upper body width. */
#define LIMB_RADIUS 0.14f
#define HAND_RADIUS 0.22f
/* A region kept before with no tracker point of its own stays while its
 * support, which fades with STAY_TAU, is above STAY_SUPPORT and it sits
 * mostly in the zone: about a second. */
#define STAY_TAU 0.6f
#define STAY_SUPPORT 0.2f
#define STAY_ZONE 0.5f
/* Without the tracker, regions this big next to the biggest stay the same
 * way. */
#define SIDE_AREA 0.3f
/* Smoothing of the person's centre, seconds. */
#define CENTRE_TAU 0.08f

static void *alloc(size_t n)
{
	return calloc(n ? n : 1, 1);
}

void pb_lock_init(struct pb_subject_lock *l, uint32_t width, uint32_t height)
{
	memset(l, 0, sizeof(*l));
	const size_t n = (size_t)width * height;
	l->w = width;
	l->h = height;
	l->keep = alloc(n * sizeof(float));
	l->zone = alloc(n * sizeof(float));
	l->target = alloc(n * sizeof(float));
	l->scratch = alloc(n * sizeof(float));
	l->sums = alloc((size_t)(width > height ? width : height) * sizeof(double) + sizeof(double));
	l->support = alloc(n * sizeof(float));
	l->prev_alpha = alloc(n * sizeof(float));
	l->bin = alloc(n);
	l->near = alloc(n);
	l->labels = alloc(n * sizeof(int32_t));
	l->parent = alloc((n + 1) * sizeof(int32_t));
	l->area = alloc((n + 1) * sizeof(int32_t));
	l->support_sum = alloc((n + 1) * sizeof(float));
	l->keep_sum = alloc((n + 1) * sizeof(float));
	l->held = alloc(n * sizeof(float));
	l->keep_hits = alloc((n + 1) * sizeof(int32_t));
	l->zone_sum = alloc((n + 1) * sizeof(float));
	l->region_support = alloc((n + 1) * sizeof(float));
	l->kept = alloc(n + 1);
}

void pb_lock_free(struct pb_subject_lock *l)
{
	free(l->keep);
	free(l->zone);
	free(l->target);
	free(l->scratch);
	free(l->sums);
	free(l->support);
	free(l->prev_alpha);
	free(l->bin);
	free(l->near);
	free(l->labels);
	free(l->parent);
	free(l->area);
	free(l->support_sum);
	free(l->keep_sum);
	free(l->held);
	free(l->keep_hits);
	free(l->zone_sum);
	free(l->region_support);
	free(l->kept);
	memset(l, 0, sizeof(*l));
}

void pb_lock_reset(struct pb_subject_lock *l)
{
	l->primed = false;
	l->have_main = false;
	l->have_face = false;
	l->joints = 0;
	l->seen_time = 0;
	l->centre_valid = false;
	l->reset_pending = true;
}

/* ------------------------------------------------------------------------- */
/* Small image helpers                                                        */

/* Square dilation of a 0/1 mask by `r` pixels, through `tmp`. */
static void dilate(const uint8_t *in, uint8_t *out, uint8_t *tmp, uint32_t w, uint32_t h, int r)
{
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *row = in + (size_t)y * w;
		uint8_t *dst = tmp + (size_t)y * w;
		int count = 0;
		for (int x = 0; x < r && x < (int)w; x++)
			count += row[x];
		for (int x = 0; x < (int)w; x++) {
			if (x + r < (int)w)
				count += row[x + r];
			if (x - r - 1 >= 0)
				count -= row[x - r - 1];
			dst[x] = count > 0;
		}
	}
	for (uint32_t x = 0; x < w; x++) {
		int count = 0;
		for (int y = 0; y < r && y < (int)h; y++)
			count += tmp[(size_t)y * w + x];
		for (int y = 0; y < (int)h; y++) {
			if (y + r < (int)h)
				count += tmp[(size_t)(y + r) * w + x];
			if (y - r - 1 >= 0)
				count -= tmp[(size_t)(y - r - 1) * w + x];
			out[(size_t)y * w + x] = count > 0;
		}
	}
}

/* Box blur of `v` in place by `r` pixels, clamped at the borders. */
static void box_blur(float *v, float *tmp, double *sums, uint32_t w, uint32_t h, int r)
{
	const float norm = 1.0f / (float)(2 * r + 1);
	for (uint32_t y = 0; y < h; y++) {
		const float *row = v + (size_t)y * w;
		sums[0] = 0.0;
		for (uint32_t x = 0; x < w; x++)
			sums[x + 1] = sums[x] + row[x];
		for (int x = 0; x < (int)w; x++) {
			const int a = x - r < 0 ? 0 : x - r, b = x + r + 1 > (int)w ? (int)w : x + r + 1;
			const double edge = (double)(2 * r + 1 - (b - a));
			const double fill = edge * (x - r < 0 ? row[0] : row[w - 1]);
			tmp[(size_t)y * w + x] = (float)(sums[b] - sums[a] + fill) * norm;
		}
	}
	for (uint32_t x = 0; x < w; x++) {
		sums[0] = 0.0;
		for (uint32_t y = 0; y < h; y++)
			sums[y + 1] = sums[y] + tmp[(size_t)y * w + x];
		for (int y = 0; y < (int)h; y++) {
			const int a = y - r < 0 ? 0 : y - r, b = y + r + 1 > (int)h ? (int)h : y + r + 1;
			const double edge = (double)(2 * r + 1 - (b - a));
			const double fill = edge * (y - r < 0 ? tmp[x] : tmp[(size_t)(h - 1) * w + x]);
			v[(size_t)y * w + x] = (float)(sums[b] - sums[a] + fill) * norm;
		}
	}
}

static int32_t find(int32_t *parent, int32_t i)
{
	while (parent[i] != i) {
		parent[i] = parent[parent[i]];
		i = parent[i];
	}
	return i;
}

static void unite(int32_t *parent, int32_t a, int32_t b)
{
	a = find(parent, a);
	b = find(parent, b);
	if (a < b)
		parent[b] = a;
	else if (b < a)
		parent[a] = b;
}

/* Labels the 8-connected regions of `bin`. labels[i] is the region of pixel
 * i (its root, 1 based) or 0. Returns the highest label used. */
static int32_t label_regions(struct pb_subject_lock *l)
{
	const uint32_t w = l->w, h = l->h;
	int32_t next = 1;
	l->parent[0] = 0;
	for (uint32_t y = 0; y < h; y++) {
		for (uint32_t x = 0; x < w; x++) {
			const size_t i = (size_t)y * w + x;
			if (!l->bin[i]) {
				l->labels[i] = 0;
				continue;
			}
			int32_t nb[4];
			int count = 0;
			if (x > 0 && l->labels[i - 1])
				nb[count++] = l->labels[i - 1];
			if (y > 0) {
				const size_t up = i - w;
				if (x > 0 && l->labels[up - 1])
					nb[count++] = l->labels[up - 1];
				if (l->labels[up])
					nb[count++] = l->labels[up];
				if (x + 1 < w && l->labels[up + 1])
					nb[count++] = l->labels[up + 1];
			}
			if (!count) {
				l->parent[next] = next;
				l->labels[i] = next++;
				continue;
			}
			int32_t m = nb[0];
			for (int k = 1; k < count; k++)
				if (nb[k] < m)
					m = nb[k];
			l->labels[i] = m;
			for (int k = 0; k < count; k++)
				if (nb[k] != m)
					unite(l->parent, m, nb[k]);
		}
	}
	const size_t n = (size_t)w * h;
	for (size_t i = 0; i < n; i++)
		if (l->labels[i])
			l->labels[i] = find(l->parent, l->labels[i]);
	return next - 1;
}

/* ------------------------------------------------------------------------- */
/* Main person and zone                                                       */

static float overlap(float ax0, float ay0, float ax1, float ay1, float bx0, float by0, float bx1, float by1)
{
	const float iw = fminf(ax1, bx1) - fmaxf(ax0, bx0);
	const float ih = fminf(ay1, by1) - fmaxf(ay0, by0);
	if (iw <= 0.0f || ih <= 0.0f)
		return 0.0f;
	const float inter = iw * ih;
	const float uni = (ax1 - ax0) * (ay1 - ay0) + (bx1 - bx0) * (by1 - by0) - inter;
	return uni > 0.0f ? inter / uni : 0.0f;
}

/* Picks the main person from a tracker result: the biggest upper body, and
 * the one seen before when it is still there. A face with no body makes a
 * body box below it; so do pose joints with neither. Returns false when
 * nobody is there. */
static bool pick_main(struct pb_subject_lock *l, const struct pb_track_result *r)
{
	const float W = (float)l->w, H = (float)l->h;
	float boxes[PB_TRACK_MAX * 3][4];
	int n = 0;
	for (int i = 0; i < r->bodies; i++) {
		boxes[n][0] = r->body[i].x0 * W;
		boxes[n][1] = r->body[i].y0 * H;
		boxes[n][2] = r->body[i].x1 * W;
		boxes[n][3] = r->body[i].y1 * H;
		n++;
	}
	if (!n) {
		for (int i = 0; i < r->faces; i++) {
			const float fw = (r->face[i].x1 - r->face[i].x0) * W;
			const float fh = (r->face[i].y1 - r->face[i].y0) * H;
			const float cx = (r->face[i].x0 + r->face[i].x1) * 0.5f * W;
			boxes[n][0] = cx - fw * 1.7f;
			boxes[n][2] = cx + fw * 1.7f;
			boxes[n][1] = r->face[i].y0 * H - fh * 0.3f;
			boxes[n][3] = r->face[i].y1 * H + fh * 2.5f;
			n++;
		}
	}
	if (!n) {
		for (int i = 0; i < r->poses; i++) {
			const struct pb_track_pose *p = &r->pose[i];
			if (p->count < 2)
				continue;
			float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
			for (int k = 0; k < p->count; k++) {
				x0 = fminf(x0, p->x[k] * W);
				x1 = fmaxf(x1, p->x[k] * W);
				y0 = fminf(y0, p->y[k] * H);
				y1 = fmaxf(y1, p->y[k] * H);
			}
			const float pad = fmaxf(x1 - x0, y1 - y0) * 0.2f + 4.0f;
			boxes[n][0] = x0 - pad;
			boxes[n][1] = y0 - pad;
			boxes[n][2] = x1 + pad;
			boxes[n][3] = y1 + pad;
			n++;
		}
	}
	if (!n)
		return false;

	int best = 0;
	float best_score = -1.0f;
	for (int i = 0; i < n; i++) {
		const float area = (boxes[i][2] - boxes[i][0]) * (boxes[i][3] - boxes[i][1]);
		const float same = l->have_main ? overlap(boxes[i][0], boxes[i][1], boxes[i][2], boxes[i][3], l->bx0,
							  l->by0, l->bx1, l->by1)
						: 0.0f;
		const float score = area * (1.0f + 3.0f * same);
		if (score > best_score) {
			best_score = score;
			best = i;
		}
	}
	l->bx0 = boxes[best][0];
	l->by0 = boxes[best][1];
	l->bx1 = boxes[best][2];
	l->by1 = boxes[best][3];
	l->have_main = true;

	/* The face and the pose that sit in this body. */
	const float bw = l->bx1 - l->bx0, bh = l->by1 - l->by0;
	l->have_face = false;
	float best_face = 0.0f;
	for (int i = 0; i < r->faces; i++) {
		const float cx = (r->face[i].x0 + r->face[i].x1) * 0.5f * W;
		const float cy = (r->face[i].y0 + r->face[i].y1) * 0.5f * H;
		const float size = (r->face[i].x1 - r->face[i].x0) * W;
		if (cx < l->bx0 || cx > l->bx1 || cy < l->by0 - 0.2f * bh || cy > l->by1 || size <= best_face)
			continue;
		best_face = size;
		l->have_face = true;
		l->fx0 = r->face[i].x0 * W;
		l->fy0 = r->face[i].y0 * H;
		l->fx1 = r->face[i].x1 * W;
		l->fy1 = r->face[i].y1 * H;
	}
	l->joints = 0;
	int best_pose = -1, best_hits = 0;
	for (int i = 0; i < r->poses; i++) {
		int hits = 0;
		for (int k = 0; k < r->pose[i].count; k++) {
			const float x = r->pose[i].x[k] * W, y = r->pose[i].y[k] * H;
			hits += x >= l->bx0 - 0.5f * bw && x <= l->bx1 + 0.5f * bw && y >= l->by0 - 0.5f * bh;
		}
		if (hits > best_hits) {
			best_hits = hits;
			best_pose = i;
		}
	}
	if (best_pose >= 0) {
		const struct pb_track_pose *p = &r->pose[best_pose];
		for (int k = 0; k < p->count; k++) {
			l->jx[l->joints] = p->x[k] * W;
			l->jy[l->joints] = p->y[k] * H;
			l->jid[l->joints] = p->joint[k];
			l->joints++;
		}
	}
	return true;
}

static float seg_distance(float px, float py, float ax, float ay, float bx, float by)
{
	const float vx = bx - ax, vy = by - ay;
	const float len2 = vx * vx + vy * vy;
	float t = len2 > 0.0f ? ((px - ax) * vx + (py - ay) * vy) / len2 : 0.0f;
	t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
	const float dx = px - (ax + t * vx), dy = py - (ay + t * vy);
	return sqrtf(dx * dx + dy * dy);
}

static int joint_index(const struct pb_subject_lock *l, int id)
{
	for (int k = 0; k < l->joints; k++)
		if (l->jid[k] == id)
			return k;
	return -1;
}

static const int limbs[][2] = {
	{PB_JOINT_NECK, PB_JOINT_L_SHOULDER},   {PB_JOINT_NECK, PB_JOINT_R_SHOULDER},
	{PB_JOINT_L_SHOULDER, PB_JOINT_L_ELBOW}, {PB_JOINT_L_ELBOW, PB_JOINT_L_WRIST},
	{PB_JOINT_R_SHOULDER, PB_JOINT_R_ELBOW}, {PB_JOINT_R_ELBOW, PB_JOINT_R_WRIST},
	{PB_JOINT_L_SHOULDER, PB_JOINT_L_HIP},   {PB_JOINT_R_SHOULDER, PB_JOINT_R_HIP},
	{PB_JOINT_NOSE, PB_JOINT_NECK},
};

/* The soft zone around the main person: 1 near them, falling to 0, and at
 * least `floor` everywhere (the relax after the tracker lost them). */
static void build_zone(struct pb_subject_lock *l, float margin, float floor)
{
	const uint32_t w = l->w, h = l->h;
	const float bw = l->bx1 - l->bx0;
	const float room = ZONE_ROOM * bw * margin;
	const float fall = ZONE_FALL * bw * (margin > 0.5f ? margin : 0.5f) + 1.0f;
	/* The body box grows by the room and opens to the bottom. */
	const float x0 = l->bx0 - room, x1 = l->bx1 + room, y0 = l->by0 - room;
	const float bcx = (x0 + x1) * 0.5f, bhx = (x1 - x0) * 0.5f;
	const float top = y0;
	const float mid = (l->by0 + l->by1) * 0.5f;

	float fcx = 0.0f, fcy = 0.0f, fr = 0.0f;
	if (l->have_face) {
		fcx = (l->fx0 + l->fx1) * 0.5f;
		fcy = (l->fy0 + l->fy1) * 0.5f;
		fr = 0.8f * fmaxf(l->fx1 - l->fx0, l->fy1 - l->fy0) + room;
	}

	struct {
		float ax, ay, bx, by, r;
	} caps[sizeof(limbs) / sizeof(limbs[0]) + 2];
	int ncaps = 0;
	for (size_t i = 0; i < sizeof(limbs) / sizeof(limbs[0]); i++) {
		const int a = joint_index(l, limbs[i][0]), b = joint_index(l, limbs[i][1]);
		if (a < 0 || b < 0)
			continue;
		caps[ncaps].ax = l->jx[a];
		caps[ncaps].ay = l->jy[a];
		caps[ncaps].bx = l->jx[b];
		caps[ncaps].by = l->jy[b];
		caps[ncaps].r = LIMB_RADIUS * bw + room;
		ncaps++;
	}
	const int hands[] = {PB_JOINT_L_WRIST, PB_JOINT_R_WRIST};
	for (int i = 0; i < 2; i++) {
		const int a = joint_index(l, hands[i]);
		if (a < 0)
			continue;
		caps[ncaps].ax = caps[ncaps].bx = l->jx[a];
		caps[ncaps].ay = caps[ncaps].by = l->jy[a];
		caps[ncaps].r = HAND_RADIUS * bw + room;
		ncaps++;
	}

	for (uint32_t y = 0; y < h; y++) {
		const float py = (float)y + 0.5f;
		for (uint32_t x = 0; x < w; x++) {
			const float px = (float)x + 0.5f;
			/* Box open at the bottom: distance outside it. */
			const float spread = py > mid ? (py - mid) * ZONE_SPREAD : 0.0f;
			const float dx = fabsf(px - bcx) - bhx - spread;
			const float dy = top - py;
			float d = dx > 0.0f && dy > 0.0f ? sqrtf(dx * dx + dy * dy) : fmaxf(dx, dy);
			if (l->have_face) {
				const float ex = px - fcx, ey = py - fcy;
				d = fminf(d, sqrtf(ex * ex + ey * ey) - fr);
			}
			for (int c = 0; c < ncaps; c++)
				d = fminf(d, seg_distance(px, py, caps[c].ax, caps[c].ay, caps[c].bx, caps[c].by) -
						     caps[c].r);
			float z = d <= 0.0f ? 1.0f : (d >= fall ? 0.0f : 1.0f - d / fall);
			z = z * z * (3.0f - 2.0f * z);
			l->zone[(size_t)y * w + x] = z > floor ? z : floor;
		}
	}
}

/* Marks the regions within a few pixels of (x, y). */
static void keep_near(struct pb_subject_lock *l, float fx, float fy)
{
	const int r = 3;
	const int cx = (int)fx, cy = (int)fy;
	for (int y = cy - r; y <= cy + r; y++) {
		if (y < 0 || y >= (int)l->h)
			continue;
		for (int x = cx - r; x <= cx + r; x++) {
			if (x < 0 || x >= (int)l->w)
				continue;
			const int32_t lab = l->labels[(size_t)y * l->w + x];
			if (lab)
				l->kept[lab] = 1;
		}
	}
}

/* ------------------------------------------------------------------------- */

static void update_centre(struct pb_subject_lock *l, const float *alpha, bool tracked, float seconds)
{
	float cx, cy;
	if (tracked && l->have_face) {
		cx = (l->fx0 + l->fx1) * 0.5f;
		cy = (l->fy0 + l->fy1) * 0.5f;
	} else if (tracked) {
		cx = (l->bx0 + l->bx1) * 0.5f;
		cy = l->by0 + 0.25f * (l->by1 - l->by0);
	} else {
		double sx = 0.0, sy = 0.0, s = 0.0;
		for (uint32_t y = 0; y < l->h; y += 2)
			for (uint32_t x = 0; x < l->w; x += 2) {
				const float a = alpha[(size_t)y * l->w + x];
				sx += a * x;
				sy += a * y;
				s += a;
			}
		if (s < 0.002 * (double)l->w * l->h / 4.0)
			return; /* nobody: hold the last centre */
		cx = (float)(sx / s);
		cy = (float)(sy / s);
	}
	cx /= (float)l->w;
	cy /= (float)l->h;
	if (!l->centre_valid) {
		l->cx = cx;
		l->cy = cy;
		l->centre_valid = true;
		return;
	}
	const float k = 1.0f - expf(-seconds / CENTRE_TAU);
	l->cx += (cx - l->cx) * k;
	l->cy += (cy - l->cy) * k;
}

void pb_lock_process(struct pb_subject_lock *l, float *alpha, const struct pb_lock_params *p,
		     const struct pb_track_result *track, uint64_t track_time, uint64_t frame_time, float seconds)
{
	const uint32_t w = l->w, h = l->h;
	const size_t n = (size_t)w * h;

	if (l->reset_pending) {
		l->track_floor = frame_time;
		l->reset_pending = false;
	}

	/* Newest tracker result. */
	if (track && track_time && track_time != l->track_used && track_time >= l->track_floor) {
		l->track_used = track_time;
		if (pick_main(l, track))
			l->seen_time = track_time;
	}
	float age = 1e9f;
	if (l->have_main && l->seen_time && frame_time >= l->seen_time)
		age = (float)(frame_time - l->seen_time) / 1e9f;
	else if (l->have_main && l->seen_time)
		age = 0.0f; /* tracker frame newer than this matte */
	float relax = (age - HOLD_S) / RELAX_S;
	relax = relax < 0.0f ? 0.0f : (relax > 1.0f ? 1.0f : relax);
	const bool tracked = l->have_main && relax < 1.0f;

	/* Zone. */
	if (p->zone && tracked) {
		build_zone(l, p->margin, relax);
		for (size_t i = 0; i < n; i++)
			alpha[i] *= l->zone[i];
	} else {
		for (size_t i = 0; i < n; i++)
			l->zone[i] = 1.0f;
	}

	if (!p->lock) {
		l->primed = false;
		update_centre(l, alpha, tracked, seconds);
		return;
	}

	/* Regions, and which ones hold the person. */
	for (size_t i = 0; i < n; i++)
		l->bin[i] = alpha[i] > REGION_LEVEL;
	const int32_t top = label_regions(l);
	memset(l->area, 0, (size_t)(top + 1) * sizeof(int32_t));
	memset(l->support_sum, 0, (size_t)(top + 1) * sizeof(float));
	memset(l->keep_sum, 0, (size_t)(top + 1) * sizeof(float));
	memset(l->keep_hits, 0, (size_t)(top + 1) * sizeof(int32_t));
	memset(l->zone_sum, 0, (size_t)(top + 1) * sizeof(float));
	memset(l->kept, 0, (size_t)(top + 1));
	for (size_t i = 0; i < n; i++) {
		const int32_t lab = l->labels[i];
		if (!lab)
			continue;
		l->area[lab]++;
		l->zone_sum[lab] += l->zone[i];
		if (l->primed) {
			l->support_sum[lab] += l->support[i];
			if (l->held[i] > 0.05f) {
				l->keep_sum[lab] += l->held[i];
				l->keep_hits[lab]++;
			}
		}
	}
	/* What each region carries over: the mean support it had, fading. */
	const float fade = expf(-seconds / STAY_TAU);
	for (int32_t lab = 1; lab <= top; lab++)
		l->region_support[lab] = l->area[lab] ? l->support_sum[lab] / (float)l->area[lab] * fade : 0.0f;

	if (tracked) {
		/* Face, chest and joints of the main person: full support. */
		if (l->have_face)
			keep_near(l, (l->fx0 + l->fx1) * 0.5f, (l->fy0 + l->fy1) * 0.5f);
		keep_near(l, (l->bx0 + l->bx1) * 0.5f, l->by0 + 0.45f * (l->by1 - l->by0));
		for (int k = 0; k < l->joints; k++)
			keep_near(l, l->jx[k], l->jy[k]);
		for (int32_t lab = 1; lab <= top; lab++) {
			if (!l->area[lab])
				continue;
			if (l->kept[lab]) {
				l->region_support[lab] = 1.0f;
				continue;
			}
			/* A hand the pose missed this time stays for a while. */
			if (l->region_support[lab] > STAY_SUPPORT && l->zone_sum[lab] > STAY_ZONE * (float)l->area[lab])
				l->kept[lab] = 1;
		}
	} else {
		/* No tracker: the biggest region, and big ones beside it for a
		 * while after they were kept. */
		int32_t biggest = 0;
		for (int32_t lab = 1; lab <= top; lab++)
			if (l->area[lab] > l->area[biggest])
				biggest = lab;
		if (biggest) {
			l->kept[biggest] = 1;
			l->region_support[biggest] = 1.0f;
			for (int32_t lab = 1; lab <= top; lab++)
				if (lab != biggest && l->area[lab] >= SIDE_AREA * l->area[biggest] &&
				    l->region_support[lab] > STAY_SUPPORT)
					l->kept[lab] = 1;
		}
	}

	/* Keep target: the kept regions, reaching a little past their edge. */
	for (size_t i = 0; i < n; i++) {
		const int32_t lab = l->labels[i];
		const bool kept = lab && l->kept[lab];
		l->bin[i] = kept;
		l->support[i] = kept ? l->region_support[lab] : 0.0f;
	}
	dilate(l->bin, l->near, (uint8_t *)l->scratch, w, h, KEEP_REACH);
	for (size_t i = 0; i < n; i++)
		l->target[i] = l->near[i] ? 1.0f : 0.0f;
	box_blur(l->target, l->scratch, l->sums, w, h, KEEP_SOFT);

	if (!l->primed) {
		memcpy(l->keep, l->target, n * sizeof(float));
		for (size_t i = 0; i < n; i++)
			l->held[i] = l->labels[i] && l->kept[l->labels[i]] ? l->keep[i] : 0.0f;
		l->primed = true;
	} else {
		/* Matte that is new this frame (the person's edge moving) is kept
		 * at once, so the person never lags. Matte that was already there
		 * and is newly kept (something joining the person) fades in;
		 * anything dropped fades out. */
		const float in = 1.0f - expf(-seconds / FADE_IN);
		const float out = 1.0f - expf(-seconds / FADE_OUT);
		for (size_t i = 0; i < n; i++) {
			const float t = l->target[i], k = l->keep[i];
			if (t > k)
				l->keep[i] = l->prev_alpha[i] < SEEN_LEVEL ? t : k + (t - k) * in;
			else
				l->keep[i] = k + (t - k) * out;
		}
		/* A dropped region fades as a whole from the weight it had,
		 * so one that moves off does not vanish where it moves to. */
		for (int32_t lab = 1; lab <= top; lab++) {
			float fade_to = -1.0f; /* kept: leave it */
			if (!l->kept[lab] && l->keep_hits[lab])
				fade_to = l->keep_sum[lab] / (float)l->keep_hits[lab] * (1.0f - out);
			l->region_support[lab] = fade_to;
		}
		/* What each region pixel holds as part of its region, for the
		 * next frame's fade. The halo a kept region throws around itself
		 * is not part of any region, so a separate region sitting in it
		 * fades from what it held, not from the halo. */
		for (size_t i = 0; i < n; i++) {
			const int32_t lab = l->labels[i];
			float held = 0.0f;
			if (lab && l->kept[lab]) {
				held = l->keep[i];
			} else if (lab && l->region_support[lab] >= 0.0f) {
				l->keep[i] = fmaxf(l->keep[i], l->region_support[lab]);
				held = l->region_support[lab];
			}
			l->held[i] = held;
		}
	}
	memcpy(l->prev_alpha, alpha, n * sizeof(float));

	for (size_t i = 0; i < n; i++)
		alpha[i] *= l->keep[i];
	update_centre(l, alpha, tracked, seconds);
}
