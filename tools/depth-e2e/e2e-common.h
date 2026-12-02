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
#include <obs-properties.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/base.h>

#include <stdarg.h>

#include <stdlib.h>
#include <string.h>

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

static inline int cmp_double(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

/* Cost of drawing `src` once:
 *   cpu_ms: render thread time inside obs_source_video_render, median of
 *           `n` paced frames.
 *   frame_ms: 30 frames drawn back to back with one wait for the GPU at the
 *           end, divided by 30, median of 7 rounds. With CPU this small it
 *           is mostly GPU time. (GPU timestamp queries read 0 on macOS
 *           OpenGL, so they are no use here.) */
struct cost {
	double cpu_ms, frame_ms;
};

static inline void draw_once(struct frame *fr, obs_source_t *src, double *cpu_ms)
{
	gs_texrender_reset(fr->tr);
	if (!gs_texrender_begin_with_color_space(fr->tr, fr->w, fr->h, GS_CS_SRGB))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)fr->w, 0.0f, (float)fr->h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	const uint64_t t0 = os_gettime_ns();
	obs_source_video_render(src);
	if (cpu_ms)
		*cpu_ms = (double)(os_gettime_ns() - t0) / 1e6;
	gs_blend_state_pop();
	gs_texrender_end(fr->tr);
}

static inline struct cost measure(struct frame *fr, obs_source_t *src, int n)
{
	double *cpu = calloc((size_t)n, sizeof(double));
	for (int i = 0; i < n; i++) {
		obs_enter_graphics();
		draw_once(fr, src, &cpu[i]);
		obs_leave_graphics();
		os_sleep_ms(8);
	}

	double rounds[7];
	for (int r = 0; r < 7; r++) {
		const uint64_t t0 = os_gettime_ns();
		obs_enter_graphics();
		for (int i = 0; i < 30; i++)
			draw_once(fr, src, NULL);
		gs_stage_texture(fr->stage, gs_texrender_get_texture(fr->tr));
		uint8_t *d;
		uint32_t ls;
		if (gs_stagesurface_map(fr->stage, &d, &ls))
			gs_stagesurface_unmap(fr->stage);
		obs_leave_graphics();
		rounds[r] = (double)(os_gettime_ns() - t0) / 1e6 / 30.0;
		os_sleep_ms(20);
	}

	qsort(cpu, (size_t)n, sizeof(double), cmp_double);
	qsort(rounds, 7, sizeof(double), cmp_double);
	struct cost c = {cpu[n / 2], rounds[3]};
	free(cpu);
	return c;
}

static inline void print_cost(const char *label, struct cost c)
{
	printf("  %-26s render thread %5.2f ms   frame, GPU bound %5.2f ms\n", label, c.cpu_ms, c.frame_ms);
}

/* A test only source that shows one of a list of preloaded textures, so a
 * sequence plays frame exact (OBS's image source reloads files in the
 * background, which drops frames). */
struct seq_source {
	gs_texture_t **tex;
	int count;
	volatile long current;
	uint32_t w, h;
};
static struct seq_source seq_data __attribute__((unused));

static inline const char *seq_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return "e2e sequence";
}
static inline void *seq_create(obs_data_t *settings, obs_source_t *source)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(source);
	return &seq_data;
}
static inline void seq_destroy(void *data)
{
	UNUSED_PARAMETER(data);
}
static inline uint32_t seq_width(void *data)
{
	return ((struct seq_source *)data)->w;
}
static inline uint32_t seq_height(void *data)
{
	return ((struct seq_source *)data)->h;
}
static inline void seq_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct seq_source *s = data;
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_texture_t *tex = s->tex[os_atomic_load_long(&s->current)];
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(tex, 0, s->w, s->h);
	gs_enable_framebuffer_srgb(previous);
}

static struct obs_source_info seq_info __attribute__((unused)) = {
	.id = "e2e_sequence",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB | OBS_SOURCE_CUSTOM_DRAW,
	.get_name = seq_name,
	.create = seq_create,
	.destroy = seq_destroy,
	.get_width = seq_width,
	.get_height = seq_height,
	.video_render = seq_render,
};

/* Decodes a PNG to opaque RGBA and uploads it. */
static inline gs_texture_t *load_texture(const char *path, uint32_t *w, uint32_t *h)
{
	NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
	CGImageSourceRef isrc = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
	if (!isrc)
		return NULL;
	CGImageRef img = CGImageSourceCreateImageAtIndex(isrc, 0, NULL);
	CFRelease(isrc);
	if (!img)
		return NULL;
	*w = (uint32_t)CGImageGetWidth(img);
	*h = (uint32_t)CGImageGetHeight(img);
	uint8_t *px = calloc((size_t)*w * *h, 4);
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef ctx = CGBitmapContextCreate(px, *w, *h, 8, (size_t)*w * 4, cs,
						 kCGBitmapByteOrderDefault | (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
	CGContextDrawImage(ctx, CGRectMake(0, 0, *w, *h), img);
	CGContextRelease(ctx);
	CGColorSpaceRelease(cs);
	CGImageRelease(img);
	const uint8_t *planes[] = {px};
	obs_enter_graphics();
	gs_texture_t *tex = gs_texture_create(*w, *h, GS_RGBA, 1, planes, 0);
	obs_leave_graphics();
	free(px);
	return tex;
}

/* Loads f000.png, f001.png, ... from `dir` (tools/depth-quality/make_seq.py)
 * into seq_data and registers the sequence source. Returns the frame count. */
static inline int load_sequence(const char *dir)
{
	char file[1024];
	for (int n = 0;; n++) {
		snprintf(file, sizeof(file), "%s/f%03d.png", dir, n);
		if (!os_file_exists(file))
			break;
		uint32_t w, h;
		gs_texture_t *tex = load_texture(file, &w, &h);
		if (!tex)
			break;
		seq_data.tex = realloc(seq_data.tex, sizeof(gs_texture_t *) * (size_t)(n + 1));
		seq_data.tex[n] = tex;
		seq_data.count = n + 1;
		seq_data.w = w;
		seq_data.h = h;
	}
	if (seq_data.count)
		obs_register_source(&seq_info);
	else
		fprintf(stderr, "no frames in %s\n", dir);
	return seq_data.count;
}

static inline void free_sequence(void)
{
	obs_enter_graphics();
	for (int i = 0; i < seq_data.count; i++)
		gs_texture_destroy(seq_data.tex[i]);
	obs_leave_graphics();
	free(seq_data.tex);
	seq_data.tex = NULL;
	seq_data.count = 0;
}

/* E2E_MODEL=stable runs the depth filters on the Stable model. */
static inline void apply_model(obs_data_t *settings)
{
	const char *m = getenv("E2E_MODEL");
	if (m && strcmp(m, "stable") == 0)
		obs_data_set_int(settings, "depth_model", 1);
}

/* The plugin's log lines, stamped with the run and frame being played, so
 * a model load or handover can be placed in the sequence. */
static const char *log_run __attribute__((unused)) = "setup";
static volatile long log_frame __attribute__((unused)) = -1;
static uint64_t log_t0 __attribute__((unused));

static inline void log_handler(int lvl, const char *msg, va_list args, void *param)
{
	UNUSED_PARAMETER(param);
	char line[1024];
	vsnprintf(line, sizeof(line), msg, args);
	/* Warnings and errors, and the plugin's depth lines (debug ones too). */
	if (lvl > LOG_WARNING && strncmp(line, "[depth", 6) != 0)
		return;
	printf("  [%7.2f s, %s frame %3ld] %s\n", (double)(os_gettime_ns() - log_t0) / 1e9, log_run,
	       os_atomic_load_long(&log_frame), line);
	fflush(stdout);
}

static inline void print_status(const char *label, obs_source_t *filter)
{
	obs_properties_t *props = obs_source_properties(filter);
	obs_property_t *p = obs_properties_get(props, "status");
	printf("  %s status: %s\n", label, p ? obs_property_description(p) : "(none)");
	obs_properties_destroy(props);
}

/* Renders until the status line reports a time per depth map, so the
 * model `want` has loaded and run. A first Neural Engine compile on a busy Mac can
 * take minutes. Returns the seconds it took, or -1 after `limit` seconds. */
static inline double wait_running(struct frame *fr, obs_source_t *src, obs_source_t *filter, const char *want,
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
