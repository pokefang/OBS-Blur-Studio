/*
 * Helpers shared by the headless depth tests: start libobs from OBS.app,
 * render a source the way OBS would, and save PNGs.
 */

#pragma once

#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>

#include <obs.h>
#include <obs-module.h>
#include <util/platform.h>

#define OBS_APP "/Applications/OBS.app"

static inline bool save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t linesize)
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

static inline bool load_module(const char *bundle, const char *name)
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
static inline void render(struct frame *fr, obs_source_t *src)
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

static inline void render_for(struct frame *fr, obs_source_t *src, double seconds)
{
	uint64_t end = os_gettime_ns() + (uint64_t)(seconds * 1e9);
	while (os_gettime_ns() < end) {
		render(fr, src);
		os_sleep_ms(16);
	}
}

static inline bool save(struct frame *fr, const char *dir, const char *name)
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

/* Starts libobs headless (OpenGL, 1920x1080 canvas, its own config folder
 * in `out`) and loads OBS's image source and the built plugin. */
static inline bool start_obs(const char *plugin, const char *out)
{
	char config[1024];
	snprintf(config, sizeof(config), "%s/obs-config", out);
	os_mkdirs(config);

	if (!obs_startup("en-US", config, NULL)) {
		fprintf(stderr, "obs_startup failed\n");
		return false;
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
		return false;
	}

	return load_module(OBS_APP "/Contents/PlugIns/image-source.plugin", "image-source") &&
	       load_module(plugin, "obs-power-blur");
}

static inline void frame_init(struct frame *fr, uint32_t w, uint32_t h)
{
	fr->w = w;
	fr->h = h;
	obs_enter_graphics();
	fr->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	fr->stage = gs_stagesurface_create(w, h, GS_RGBA);
	obs_leave_graphics();
}

static inline void frame_free(struct frame *fr)
{
	obs_enter_graphics();
	gs_texrender_destroy(fr->tr);
	gs_stagesurface_destroy(fr->stage);
	obs_leave_graphics();
}

/* Mean wall time of one frame of `src`: render, then wait for the GPU by
 * mapping the result, as a rough cost with GPU work included. */
static inline double time_frames(struct frame *fr, obs_source_t *src, int n)
{
	uint64_t s = os_gettime_ns();
	for (int i = 0; i < n; i++) {
		render(fr, src);
		obs_enter_graphics();
		gs_flush();
		uint8_t *d;
		uint32_t ls;
		if (gs_stagesurface_map(fr->stage, &d, &ls))
			gs_stagesurface_unmap(fr->stage);
		obs_leave_graphics();
	}
	return (double)(os_gettime_ns() - s) / 1e6 / n;
}
