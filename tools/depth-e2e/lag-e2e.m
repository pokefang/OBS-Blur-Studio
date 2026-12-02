/*
 * Headless test of how far depth trails the picture, without the OBS app.
 *
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir lag sequence_dir
 *
 * The sequence is a folder from tools/depth-quality/make_lag_seq.py: a
 * still camera and a cutout that moves right, stops, moves left and stops,
 * then a cut to the mirror image. For each setup below it puts a fresh
 * Depth Blur in its Depth map view on its own copy of the sequence, waits
 * until the model runs on the first frame, then plays the sequence frame
 * exact at 30 fps. The Depth map view shows the very depth Depth Key cuts
 * with (same worker, smoothing and upload), but as a continuous value, so
 * it does not depend on where a cutoff falls. Every frame is kept, halved
 * to 640x360 and one channel, and written to <setup>/depth_640x360.u8 (PNG
 * encoding is far too slow to keep 30 fps). The plugin's timing log (frame
 * age when the model starts, model time, how far the depth trails the
 * picture) and status line are printed for each setup.
 *
 * tools/depth-e2e/lag-measure.py turns them into lag in frames.
 *
 * Uses its own empty config folder, so it never touches the OBS profile.
 */

#include "e2e-common.h"

struct setup {
	const char *name;
	int model; /* 0 Standard, 1 Stable */
	double smoothing;
};

/* Default smoothing, and none. */
static const struct setup setups[] = {
	{"standard", 0, 60.0},
	{"stable", 1, 60.0},
	{"standard-nosmooth", 0, 0.0},
	{"stable-nosmooth", 1, 0.0},
};

static void play(const char *out, const struct setup *su)
{
	char dir[1024], path[1100];
	snprintf(dir, sizeof(dir), "%s/%s", out, su->name);
	os_mkdirs(dir);

	obs_source_t *src = obs_source_create("e2e_sequence", su->name, NULL, NULL);
	obs_data_t *ks = obs_data_create();
	obs_data_set_int(ks, "view", 1);
	obs_data_set_int(ks, "depth_model", su->model);
	obs_data_set_double(ks, "smoothing", su->smoothing);
	obs_source_t *filter = obs_source_create("depth_blur_filter", su->name, ks, NULL);
	obs_source_filter_add(src, filter);

	struct frame fr;
	frame_init(&fr, seq_data.w, seq_data.h);
	const uint32_t hw = fr.w / 2, hh = fr.h / 2;
	const int total = seq_data.count;
	uint8_t *kept = calloc((size_t)total * hw * hh, 1);

	log_run = su->name;
	os_atomic_set_long(&log_frame, -1);
	os_atomic_set_long(&seq_data.current, 0);
	printf("%s: model running after %.1f s\n", su->name,
	       wait_running(&fr, src, filter, su->model ? "Stable" : "Standard", 600.0));
	render_for(&fr, src, 3.0);

	const uint64_t period = 1000000000ULL / 30ULL;
	uint64_t next = os_gettime_ns();
	for (int i = 0; i < total; i++) {
		os_atomic_set_long(&seq_data.current, i);
		os_atomic_set_long(&log_frame, i);
		obs_enter_graphics();
		draw_once(&fr, src, NULL);
		gs_stage_texture(fr.stage, gs_texrender_get_texture(fr.tr));
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(fr.stage, &data, &linesize)) {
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
		next += period;
		os_sleepto_ns(next);
	}
	os_atomic_set_long(&log_frame, -1);
	print_status(su->name, filter);

	snprintf(path, sizeof(path), "%s/depth_%ux%u.u8", dir, hw, hh);
	FILE *raw = fopen(path, "wb");
	fwrite(kept, (size_t)hw * hh, (size_t)total, raw);
	fclose(raw);
	free(kept);

	frame_free(&fr);
	obs_source_filter_remove(src, filter);
	obs_source_release(filter);
	obs_source_release(src);
	obs_data_release(ks);
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 5) {
			fprintf(stderr, "usage: %s obs-power-blur.plugin image out_dir sequence_dir\n", argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *out = argv[3], *seq = argv[4];
		log_t0 = os_gettime_ns();
		base_set_log_handler(log_handler, NULL);
		if (!start_obs(plugin, out))
			return 1;
		if (!load_sequence(seq))
			return 1;

		for (size_t i = 0; i < sizeof(setups) / sizeof(setups[0]); i++)
			play(out, &setups[i]);

		free_sequence();
		obs_shutdown();
		return 0;
	}
}
