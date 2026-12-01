/*
 * Headless end to end test of Depth Blur, without the OBS app.
 *
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir
 *
 * Starts libobs from /Applications/OBS.app with the OpenGL renderer, loads
 * the built plugin and OBS's image source, puts Depth Blur on an image, and
 * renders it the way OBS would until the depth model has answered. Saves
 * the Result, Depth map and Focus zones views, and a Manual focus far
 * result, as PNGs.
 *
 * E2E_MODEL=stable runs it on the Stable model.
 *
 * Uses its own empty config folder, so it never touches the OBS profile.
 */

#include "e2e-common.h"

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 4) {
			fprintf(stderr, "usage: %s obs-power-blur.plugin image out_dir\n", argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *image = argv[2], *out = argv[3];
		if (!start_obs(plugin, out))
			return 1;

		obs_data_t *is = obs_data_create();
		obs_data_set_string(is, "file", image);
		obs_source_t *src = obs_source_create("image_source", "image", is, NULL);
		obs_data_release(is);

		obs_data_t *fs = obs_data_create();
		apply_model(fs);
		obs_source_t *filter = obs_source_create("depth_blur_filter", "depth blur", fs, NULL);
		if (!src || !filter) {
			fprintf(stderr, "could not create the image source or the filter\n");
			return 1;
		}
		obs_source_filter_add(src, filter);

		/* Wait until the image has loaded. */
		for (int i = 0; i < 200 && !obs_source_get_width(src); i++)
			os_sleep_ms(10);

		struct frame fr;
		frame_init(&fr, obs_source_get_width(src), obs_source_get_height(src));
		printf("image %ux%u\n", fr.w, fr.h);

		/* Untouched input first, with the filter off. */
		obs_source_set_enabled(filter, false);
		render_for(&fr, src, 0.2);
		save(&fr, out, "0-input.png");
		obs_source_set_enabled(filter, true);

		/* The model loads on its own thread: the first time from a new
		 * path Core ML compiles it for the Neural Engine. Time how long
		 * until the filter shows depth. */
		uint64_t t0 = os_gettime_ns();
		render_for(&fr, src, 12.0);
		printf("rendered for %.1f s while the model loaded and settled\n", (double)(os_gettime_ns() - t0) / 1e9);

		/* Defaults: focus on the nearest subject. */
		save(&fr, out, "1-result-nearest.png");

		obs_data_set_int(fs, "view", 1);
		obs_source_update(filter, fs);
		render_for(&fr, src, 0.5);
		save(&fr, out, "2-depth-map.png");

		obs_data_set_int(fs, "view", 2);
		obs_source_update(filter, fs);
		render_for(&fr, src, 0.5);
		save(&fr, out, "3-focus-zones-nearest.png");

		/* Manual focus on the far background (the window). */
		obs_data_set_int(fs, "view", 0);
		obs_data_set_int(fs, "focus_mode", 0);
		obs_data_set_double(fs, "focus_distance", 90.0);
		obs_data_set_double(fs, "max_blur", 24.0);
		obs_source_update(filter, fs);
		render_for(&fr, src, 1.0);
		save(&fr, out, "4-result-focus-far.png");

		obs_data_set_int(fs, "view", 2);
		obs_source_update(filter, fs);
		render_for(&fr, src, 0.5);
		save(&fr, out, "5-focus-zones-far.png");

		/* Rough cost of one filtered frame, GPU work included. */
		obs_data_set_int(fs, "view", 0);
		obs_source_update(filter, fs);
		const int n = 60;
		printf("%.2f ms per filtered %ux%u frame, render plus readback\n", time_frames(&fr, src, n), fr.w, fr.h);
		obs_source_set_enabled(filter, false);
		printf("%.2f ms per unfiltered frame, same measure\n", time_frames(&fr, src, n));

		obs_data_release(fs);
		frame_free(&fr);
		obs_source_filter_remove(src, filter);
		obs_source_release(filter);
		obs_source_release(src);
		obs_shutdown();
		return 0;
	}
}
