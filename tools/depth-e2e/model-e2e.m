/*
 * Headless test of the depth model choice (Standard and Stable), without
 * the OBS app.
 *
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir models sequence_dir
 *
 * The sequence is a folder from tools/depth-quality/make_seq.py. It plays
 * forward then backward (180 frames) at 30 fps, frame exact, through Depth
 * Blur's Depth map view, which is the depth the plugin really uses (after
 * its smoothing and edge refinement):
 *   1. on Standard (run "standard"),
 *   2. on Stable ("stable"),
 *   3. switching between them, with a burst of switches one frame apart
 *      ("switch", see switch_model),
 *   4. with the filter off ("none"), as a control for render times: any
 *      slow frames there come from the machine, not the filter.
 * Each run keeps every frame, halved to 640x360 and one channel, in memory
 * (PNG encoding is far too slow to keep 30 fps) and then writes them to
 * <run>/depth_640x360.u8, plus <run>/frames.csv: frame, model asked for,
 * render thread ms. tools/depth-e2e/model-compare.py turns those into
 * flicker and lag numbers and PNGs.
 *
 * Then on the still image it times one frame with no filter, Depth Blur on
 * Standard and Depth Blur on Stable, and prints each status line.
 *
 * Uses its own empty config folder, so it never touches the OBS profile.
 */

#include "e2e-common.h"

#include <obs-properties.h>
#include <util/base.h>

#include <stdarg.h>

/* The plugin's log lines, stamped with the run and frame being played, so
 * a model load or handover can be placed in the sequence. */
static const char *log_run = "setup";
static volatile long log_frame = -1;
static uint64_t log_t0;

static void log_handler(int lvl, const char *msg, va_list args, void *param)
{
	UNUSED_PARAMETER(param);
	if (lvl > LOG_INFO)
		return;
	char line[1024];
	vsnprintf(line, sizeof(line), msg, args);
	if (strncmp(line, "[depth", 6) != 0 && lvl > LOG_WARNING)
		return;
	printf("  [%7.2f s, %s frame %3ld] %s\n", (double)(os_gettime_ns() - log_t0) / 1e9, log_run,
	       os_atomic_load_long(&log_frame), line);
	fflush(stdout);
}

#define PINGPONG(n, i) ((i) < (n) ? (i) : 2 * (n)-1 - (i))

static void print_status(const char *label, obs_source_t *filter)
{
	obs_properties_t *props = obs_source_properties(filter);
	obs_property_t *p = obs_properties_get(props, "status");
	printf("  %s status: %s\n", label, p ? obs_property_description(p) : "(none)");
	obs_properties_destroy(props);
}

/* Renders until the status line reports a time per depth map, so the
 * model `want` has loaded and run. A first Neural Engine compile on a busy Mac can
 * take minutes. Returns the seconds it took, or -1 after `limit` seconds. */
static double wait_running(struct frame *fr, obs_source_t *src, obs_source_t *filter, const char *want,
			   double limit)
{
	const uint64_t t0 = os_gettime_ns();
	/* A model change takes effect on the next render. */
	render_for(fr, src, 0.05);
	for (;;) {
		obs_properties_t *props = obs_source_properties(filter);
		obs_property_t *p = obs_properties_get(props, "status");
		const char *text = p ? obs_property_description(p) : "";
		const bool running = strstr(text, "per depth map") != NULL && strstr(text, want) == text;
		obs_properties_destroy(props);
		const double s = (double)(os_gettime_ns() - t0) / 1e9;
		if (running)
			return s;
		if (s > limit)
			return -1.0;
		render_for(fr, src, 0.25);
	}
}

static void set_model(obs_source_t *filter, obs_data_t *fs, int model)
{
	obs_data_set_int(fs, "depth_model", model);
	obs_source_update(filter, fs);
}

/* Model asked for at frame i of the switching run: Standard, Stable from
 * 15 (long enough for Stable to load and take over on a busy Mac),
 * Standard from 95, then Stable, Standard, Stable on frames 120, 121 and
 * 122 (a load started and cancelled at once), and Stable to the end. */
static int switch_model(int i)
{
	if (i < 15)
		return 0;
	if (i < 95)
		return 1;
	if (i < 120 || i == 121)
		return 0;
	return 1;
}

/* Plays the sequence through `filter` on `src`. `schedule` picks the model
 * per frame, or NULL to keep `fixed`. */
static void play(obs_source_t *src, obs_source_t *filter, obs_data_t *fs, const char *out, const char *run,
		 int (*schedule)(int), int fixed)
{
	char dir[1024], path[1100];
	snprintf(dir, sizeof(dir), "%s/%s", out, run);
	os_mkdirs(dir);
	snprintf(path, sizeof(path), "%s/frames.csv", dir);
	FILE *csv = fopen(path, "w");
	fprintf(csv, "frame,model,render_ms\n");

	struct frame fr;
	frame_init(&fr, seq_data.w, seq_data.h);
	const uint32_t hw = fr.w / 2, hh = fr.h / 2;
	const int total = 2 * seq_data.count;
	uint8_t *kept = calloc((size_t)total * hw * hh, 1);

	log_run = run;
	os_atomic_set_long(&log_frame, -1);
	int model = schedule ? schedule(0) : fixed;
	set_model(filter, fs, model);
	os_atomic_set_long(&seq_data.current, 0);
	/* Load and settle on the first frame, as a camera would have run
	 * before the move starts. */
	if (strcmp(run, "none") != 0)
		printf("%s: model running after %.1f s\n", run,
		       wait_running(&fr, src, filter, model ? "Stable" : "Standard", 600.0));
	render_for(&fr, src, 2.0);
	print_status(run, filter);

	const int n = seq_data.count;
	double worst = 0.0;
	int worst_frame = -1, over = 0;
	const uint64_t period = 1000000000ULL / 30ULL;
	uint64_t next = os_gettime_ns();
	for (int i = 0; i < total; i++) {
		if (schedule && schedule(i) != model) {
			model = schedule(i);
			set_model(filter, fs, model);
		}
		os_atomic_set_long(&seq_data.current, PINGPONG(n, i));
		os_atomic_set_long(&log_frame, i);

		double ms = 0.0;
		obs_enter_graphics();
		draw_once(&fr, src, &ms);
		gs_stage_texture(fr.stage, gs_texrender_get_texture(fr.tr));
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(fr.stage, &data, &linesize)) {
			/* The Depth map view is grey: keep red, 2x2 averaged. */
			uint8_t *dst = kept + (size_t)i * hw * hh;
			for (uint32_t y = 0; y < hh; y++) {
				const uint8_t *r0 = data + (size_t)(2 * y) * linesize, *r1 = r0 + linesize;
				for (uint32_t x = 0; x < hw; x++)
					dst[(size_t)y * hw + x] =
						(uint8_t)((r0[8 * x] + r0[8 * x + 4] + r1[8 * x] + r1[8 * x + 4] + 2) / 4);
			}
			gs_stagesurface_unmap(fr.stage);
		}
		obs_leave_graphics();
		if (ms > worst) {
			worst = ms;
			worst_frame = i;
		}
		if (ms > 50.0)
			over++;
		fprintf(csv, "%d,%d,%.3f\n", i, model, ms);
		next += period;
		os_sleepto_ns(next);
	}
	os_atomic_set_long(&log_frame, -1);
	fclose(csv);
	const double seconds = (double)(os_gettime_ns() - (next - (uint64_t)total * period)) / 1e9;
	snprintf(path, sizeof(path), "%s/depth_%ux%u.u8", dir, hw, hh);
	FILE *raw = fopen(path, "wb");
	fwrite(kept, (size_t)hw * hh, (size_t)total, raw);
	fclose(raw);
	free(kept);
	printf("%s: %d frames in %.2f s (30 fps is %.2f s)\n", run, total, seconds, total / 30.0);
	printf("%s: played %d frames, render thread worst %.2f ms at frame %d, %d frames over 50 ms\n", run, total,
	       worst, worst_frame, over);
	print_status(run, filter);
	frame_free(&fr);
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 5) {
			fprintf(stderr, "usage: %s obs-power-blur.plugin image out_dir sequence_dir\n", argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *image = argv[2], *out = argv[3], *seq = argv[4];
		log_t0 = os_gettime_ns();
		base_set_log_handler(log_handler, NULL);
		if (!start_obs(plugin, out))
			return 1;
		if (!load_sequence(seq))
			return 1;

		/* 1 to 3. The sequence, through Depth Blur's Depth map view. */
		obs_source_t *src = obs_source_create("e2e_sequence", "sequence", NULL, NULL);
		obs_data_t *fs = obs_data_create();
		obs_data_set_int(fs, "view", 1);
		obs_source_t *blur = obs_source_create("depth_blur_filter", "depth blur", fs, NULL);
		obs_source_filter_add(src, blur);

		play(src, blur, fs, out, "standard", NULL, 0);
		play(src, blur, fs, out, "stable", NULL, 1);
		play(src, blur, fs, out, "switch", switch_model, 0);
		obs_source_set_enabled(blur, false);
		play(src, blur, fs, out, "none", NULL, 0);

		obs_source_filter_remove(src, blur);
		obs_source_release(blur);
		obs_source_release(src);
		obs_data_release(fs);

		/* 5. Cost of one frame of the still, Result view. */
		log_run = "cost";
		obs_data_t *is = obs_data_create();
		obs_data_set_string(is, "file", image);
		obs_source_t *still = obs_source_create("image_source", "image", is, NULL);
		obs_data_release(is);
		for (int i = 0; i < 200 && !obs_source_get_width(still); i++)
			os_sleep_ms(10);
		struct frame fr;
		frame_init(&fr, obs_source_get_width(still), obs_source_get_height(still));
		const int n = 150;
		printf("cost per %ux%u frame, median of %d:\n", fr.w, fr.h, n);
		render_for(&fr, still, 0.3);
		print_cost("no filter", measure(&fr, still, n));

		obs_data_t *bs = obs_data_create();
		obs_source_t *b = obs_source_create("depth_blur_filter", "depth blur still", bs, NULL);
		obs_source_filter_add(still, b);
		for (int model = 0; model <= 1; model++) {
			set_model(b, bs, model);
			wait_running(&fr, still, b, model ? "Stable" : "Standard", 600.0);
			render_for(&fr, still, 2.0);
			print_cost(model ? "Depth Blur, Stable" : "Depth Blur, Standard", measure(&fr, still, n));
			print_status(model ? "Stable" : "Standard", b);
		}
		set_model(b, bs, 0);
		wait_running(&fr, still, b, "Standard", 600.0);
		render_for(&fr, still, 2.0);
		print_cost("Depth Blur, Standard again", measure(&fr, still, n));

		obs_source_filter_remove(still, b);
		obs_source_release(b);
		obs_data_release(bs);
		frame_free(&fr);
		obs_source_release(still);
		free_sequence();
		obs_shutdown();
		return 0;
	}
}
