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
 * Uses its own empty config folder, so it never touches the OBS profile.
 */

#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>

#include <obs.h>
#include <obs-module.h>
#include <util/platform.h>

#define OBS_APP "/Applications/OBS.app"

static bool save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t linesize)
{
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, rgba, (size_t)linesize * h, NULL);
	CGImageRef img = CGImageCreate(w, h, 8, 32, linesize, cs,
				       kCGBitmapByteOrderDefault | (CGBitmapInfo)kCGImageAlphaPremultipliedLast, dp,
				       NULL, false, kCGRenderingIntentDefault);
	NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
	CGImageDestinationRef dst =
		CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, NULL);
	CGImageDestinationAddImage(dst, img, NULL);
	bool ok = CGImageDestinationFinalize(dst);
	CFRelease(dst);
	CGImageRelease(img);
	CGDataProviderRelease(dp);
	CGColorSpaceRelease(cs);
	return ok;
}

static bool load_module(const char *bundle, const char *name)
{
	char bin[1024], data[1024];
	snprintf(bin, sizeof(bin), "%s/Contents/MacOS/%s", bundle, name);
	snprintf(data, sizeof(data), "%s/Contents/Resources", bundle);
	obs_module_t *mod = NULL;
	if (obs_open_module(&mod, bin, data) != MODULE_SUCCESS) {
		fprintf(stderr, "could not open %s\n", bin);
		return false;
	}
	return obs_init_module(mod);
}

struct frame {
	gs_texrender_t *tr;
	gs_stagesurf_t *stage;
	uint32_t w, h;
};

/* Renders the source once, as OBS would into its canvas, and stages it. */
static void render(struct frame *fr, obs_source_t *src)
{
	obs_enter_graphics();
	gs_texrender_reset(fr->tr);
	if (gs_texrender_begin_with_color_space(fr->tr, fr->w, fr->h, GS_CS_SRGB)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)fr->w, 0.0f, (float)fr->h, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(src);
		gs_blend_state_pop();
		gs_texrender_end(fr->tr);
		gs_stage_texture(fr->stage, gs_texrender_get_texture(fr->tr));
	}
	obs_leave_graphics();
}

static void render_for(struct frame *fr, obs_source_t *src, double seconds)
{
	uint64_t end = os_gettime_ns() + (uint64_t)(seconds * 1e9);
	while (os_gettime_ns() < end) {
		render(fr, src);
		os_sleep_ms(16);
	}
}

static bool save(struct frame *fr, const char *dir, const char *name)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	bool ok = false;
	obs_enter_graphics();
	uint8_t *data;
	uint32_t linesize;
	if (gs_stagesurface_map(fr->stage, &data, &linesize)) {
		ok = save_png(path, data, fr->w, fr->h, linesize);
		gs_stagesurface_unmap(fr->stage);
	}
	obs_leave_graphics();
	printf("%s %s\n", ok ? "saved" : "FAILED", path);
	return ok;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 4) {
			fprintf(stderr, "usage: %s obs-power-blur.plugin image out_dir\n", argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *image = argv[2], *out = argv[3];
		char config[1024];
		snprintf(config, sizeof(config), "%s/obs-config", out);
		os_mkdirs(config);

		if (!obs_startup("en-US", config, NULL)) {
			fprintf(stderr, "obs_startup failed\n");
			return 1;
		}

		struct obs_video_info ovi = {
			.graphics_module = OBS_APP "/Contents/Frameworks/libobs-opengl.dylib",
			.fps_num = 30,
			.fps_den = 1,
			.base_width = 1920,
			.base_height = 1080,
			.output_width = 1920,
			.output_height = 1080,
			.output_format = VIDEO_FORMAT_NV12,
			.adapter = 0,
			.gpu_conversion = true,
			.colorspace = VIDEO_CS_709,
			.range = VIDEO_RANGE_PARTIAL,
			.scale_type = OBS_SCALE_BICUBIC,
		};
		int r = obs_reset_video(&ovi);
		if (r != OBS_VIDEO_SUCCESS) {
			fprintf(stderr, "obs_reset_video failed: %d\n", r);
			return 1;
		}

		if (!load_module(OBS_APP "/Contents/PlugIns/image-source.plugin", "image-source") ||
		    !load_module(plugin, "obs-power-blur"))
			return 1;

		obs_data_t *is = obs_data_create();
		obs_data_set_string(is, "file", image);
		obs_source_t *src = obs_source_create("image_source", "image", is, NULL);
		obs_data_release(is);

		obs_data_t *fs = obs_data_create();
		obs_source_t *filter = obs_source_create("depth_blur_filter", "depth blur", fs, NULL);
		if (!src || !filter) {
			fprintf(stderr, "could not create the image source or the filter\n");
			return 1;
		}
		obs_source_filter_add(src, filter);

		/* Wait until the image has loaded. */
		for (int i = 0; i < 200 && !obs_source_get_width(src); i++)
			os_sleep_ms(10);

		struct frame fr = {.w = obs_source_get_width(src), .h = obs_source_get_height(src)};
		printf("image %ux%u\n", fr.w, fr.h);
		obs_enter_graphics();
		fr.tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		fr.stage = gs_stagesurface_create(fr.w, fr.h, GS_RGBA);
		obs_leave_graphics();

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
		uint64_t s = os_gettime_ns();
		for (int i = 0; i < n; i++) {
			render(&fr, src);
			obs_enter_graphics();
			gs_flush();
			uint8_t *d;
			uint32_t ls;
			if (gs_stagesurface_map(fr.stage, &d, &ls))
				gs_stagesurface_unmap(fr.stage);
			obs_leave_graphics();
		}
		printf("%.2f ms per filtered %ux%u frame, render plus readback\n",
		       (double)(os_gettime_ns() - s) / 1e6 / n, fr.w, fr.h);
		obs_source_set_enabled(filter, false);
		s = os_gettime_ns();
		for (int i = 0; i < n; i++) {
			render(&fr, src);
			obs_enter_graphics();
			uint8_t *d;
			uint32_t ls;
			if (gs_stagesurface_map(fr.stage, &d, &ls))
				gs_stagesurface_unmap(fr.stage);
			obs_leave_graphics();
		}
		printf("%.2f ms per unfiltered frame, same measure\n", (double)(os_gettime_ns() - s) / 1e6 / n);

		obs_data_release(fs);
		obs_enter_graphics();
		gs_texrender_destroy(fr.tr);
		gs_stagesurface_destroy(fr.stage);
		obs_leave_graphics();
		obs_source_filter_remove(src, filter);
		obs_source_release(filter);
		obs_source_release(src);
		obs_shutdown();
		return 0;
	}
}
