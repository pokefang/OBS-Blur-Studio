/*
 * OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
 * GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit test of the subject lock (src/subject-lock.c), no libobs.
 *
 *   tools/subject-lock-test/run.sh
 *
 * 1. Halo leak: a person block and a separate distractor (alpha 0.9) that
 *    never touches it, a few matte pixels away, held 3 seconds, with and
 *    without a tracker result. The distractor must be gone, apart from the
 *    few pixels the kept person's halo reaches.
 * 2. Moving drop: the distractor touches the person (and is kept with it)
 *    for a second, then slides away at 6 px a frame. It must fade out over
 *    several frames rather than vanish in one, and be gone soon after.
 * Prints each figure and PASS or FAIL, and exits 1 on any FAIL.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "subject-lock.h"

#define W 512
#define H 288

static int failures;

static void check(const char *what, double value, double limit, int below)
{
	const int ok = below ? value <= limit : value >= limit;
	printf("  %-52s %6.3f  %s %.3f  %s\n", what, value, below ? "<=" : ">=", limit, ok ? "PASS" : "FAIL");
	failures += !ok;
}

static void draw(float *a, int dx0, int dx1, int dy0)
{
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			float v = 0.0f;
			if (x >= 100 && x < 200 && y >= 60)
				v = 1.0f;
			if (x >= dx0 && x < dx1 && y >= dy0)
				v = 0.9f;
			a[y * W + x] = v;
		}
}

static double mean_in(const float *a, int x0, int x1, int y0)
{
	double sum = 0.0;
	int n = 0;
	for (int y = y0; y < H; y++)
		for (int x = x0 < 0 ? 0 : x0; x < x1 && x < W; x++) {
			sum += a[y * W + x];
			n++;
		}
	return n ? sum / n : 0.0;
}

static void track(struct pb_track_result *tr)
{
	*tr = (struct pb_track_result){0};
	tr->bodies = 1;
	tr->body[0] = (struct pb_track_box){100.f / W, 60.f / H, 200.f / W, 200.f / H};
}

static double halo_leak(int gap, int use_track)
{
	struct pb_subject_lock l;
	pb_lock_init(&l, W, H);
	float *a = malloc(sizeof(float) * W * H);
	struct pb_track_result tr;
	track(&tr);
	const struct pb_lock_params p = {.lock = true, .zone = false, .margin = 1.0f};
	double m = 0.0;
	for (int f = 0; f < 90; f++) {
		draw(a, 200 + gap, 260, 100);
		const uint64_t t = 1000000000ULL + (uint64_t)f * 33333333ULL;
		pb_lock_process(&l, a, &p, use_track ? &tr : NULL, use_track ? t : 0, t, 1.0f / 30.0f);
		if (f == 89)
			m = mean_in(a, 200 + gap, 260, 100);
	}
	free(a);
	pb_lock_free(&l);
	return m;
}

static void moving_drop(double *worst_step, int *frames_to_gone)
{
	struct pb_subject_lock l;
	pb_lock_init(&l, W, H);
	float *a = malloc(sizeof(float) * W * H);
	struct pb_track_result tr;
	track(&tr);
	const struct pb_lock_params p = {.lock = true, .zone = false, .margin = 1.0f};
	double prev = -1.0;
	*worst_step = 0.0;
	*frames_to_gone = -1;
	int x = 195; /* overlapping the person: one region */
	for (int f = 0; f < 120; f++) {
		if (f >= 30)
			x += 6;
		draw(a, x, x + 60, 100);
		const uint64_t t = 1000000000ULL + (uint64_t)f * 33333333ULL;
		pb_lock_process(&l, a, &p, &tr, t, t, 1.0f / 30.0f);
		/* The distractor's own pixels, past the person's halo. */
		const int x0 = x > 215 ? x : 215;
		const double m = x + 60 > x0 ? mean_in(a, x0, x + 60, 100) : 0.0;
		if (f > 30 && prev >= 0.0 && x > 215 && fabs(m - prev) > *worst_step)
			*worst_step = fabs(m - prev);
		if (f > 30 && x > 215 && m < 0.02 && *frames_to_gone < 0)
			*frames_to_gone = f - 30;
		prev = x > 215 ? m : -1.0;
	}
	free(a);
	pb_lock_free(&l);
}

int main(void)
{
	printf("halo leak (distractor mean after 3 s, input 0.9)\n");
	const int gaps[] = {2, 4, 8, 16};
	const double limits[] = {0.07, 0.04, 0.01, 0.01};
	for (int i = 0; i < 4; i++)
		for (int tr = 0; tr < 2; tr++) {
			char what[96];
			snprintf(what, sizeof(what), "gap %2d px, tracker %s", gaps[i], tr ? "on" : "off");
			check(what, halo_leak(gaps[i], tr), limits[i], 1);
		}

	printf("moving drop (distractor kept with the person, then sliding off)\n");
	double step;
	int gone;
	moving_drop(&step, &gone);
	check("largest frame to frame change of its matte", step, 0.35, 1);
	check("frames from leaving until gone", gone < 0 ? 999 : gone, 60, 1);
	check("frames from leaving until gone (not instant)", gone < 0 ? 999 : gone, 3, 0);

	printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
