/*
 * Headless end to end test of Depth Key, without the OBS app.
 *
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir key [sequence_dir]
 *
 * Starts libobs from /Applications/OBS.app with the OpenGL renderer, loads
 * the built plugin and OBS's image source, and:
 *   1. Keys a still image with the defaults until the depth model has
 *      answered, and saves the Result (RGBA with real alpha), Matte and
 *      Overlay views, plus Manual cutoff and Shrink / grow variants.
 *   2. Puts the keyed image in a scene over a solid colour layer and saves
 *      the scene, which shows the alpha composites in OBS itself.
 *   3. Times one frame with no filter, Depth Blur, Depth Key, both on one
 *      source (one shared model), and both on two separate sources (two
 *      models), and prints each filter's status line.
 *   4. With a sequence folder (f000.png, f001.png, ... from
 *      tools/depth-quality/make_seq.py), plays it frame exact at 30 fps
 *      through a Depth Key with default settings and saves every keyed
 *      frame as seq/kNNN.png.
 *
 * Uses its own empty config folder, so it never touches the OBS profile.
 */

#include "e2e-common.h"

#include <obs-properties.h>
#include <util/threading.h>

static obs_source_t *make_image(const char *name, const char *file)
{
	obs_data_t *is = obs_data_create();
	obs_data_set_string(is, "file", file);
	obs_source_t *src = obs_source_create("image_source", name, is, NULL);
	obs_data_release(is);
	for (int i = 0; src && i < 200 && !obs_source_get_width(src); i++)
		os_sleep_ms(10);
	return src;
}

static obs_source_t *add_filter(obs_source_t *src, const char *id, const char *name, obs_data_t *settings)
{
	obs_source_t *f = obs_source_create(id, name, settings, NULL);
	if (f)
		obs_source_filter_add(src, f);
	return f;
}

static int cmp_double(const void *a, const void *b)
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

static void draw_once(struct frame *fr, obs_source_t *src, double *cpu_ms)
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

static struct cost measure(struct frame *fr, obs_source_t *src, int n)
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

static void print_cost(const char *label, struct cost c)
{
	printf("  %-26s render thread %5.2f ms   frame, GPU bound %5.2f ms\n", label, c.cpu_ms, c.frame_ms);
}

static void print_status(const char *label, obs_source_t *filter)
{
	obs_properties_t *props = obs_source_properties(filter);
	obs_property_t *p = obs_properties_get(props, "status");
	printf("  %s status: %s\n", label, p ? obs_property_description(p) : "(none)");
	obs_properties_destroy(props);
}

static void set_and_save(struct frame *fr, obs_source_t *src, obs_source_t *filter, obs_data_t *fs, const char *out,
			 const char *name)
{
	obs_source_update(filter, fs);
	render_for(fr, src, 0.6);
	save(fr, out, name);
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
static struct seq_source seq_data;

static const char *seq_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return "e2e sequence";
}
static void *seq_create(obs_data_t *settings, obs_source_t *source)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(source);
	return &seq_data;
}
static void seq_destroy(void *data)
{
	UNUSED_PARAMETER(data);
}
static uint32_t seq_width(void *data)
{
	return ((struct seq_source *)data)->w;
}
static uint32_t seq_height(void *data)
{
	return ((struct seq_source *)data)->h;
}
static void seq_render(void *data, gs_effect_t *unused)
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

static struct obs_source_info seq_info = {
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
static gs_texture_t *load_texture(const char *path, uint32_t *w, uint32_t *h)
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

static int play_sequence(obs_source_t *key, const char *seq, const char *out)
{
	char dir[1024], file[1024];
	snprintf(dir, sizeof(dir), "%s/seq", out);
	os_mkdirs(dir);

	for (int n = 0;; n++) {
		snprintf(file, sizeof(file), "%s/f%03d.png", seq, n);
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
	if (!seq_data.count) {
		fprintf(stderr, "no frames in %s\n", seq);
		return 1;
	}

	obs_register_source(&seq_info);
	obs_source_t *src = obs_source_create("e2e_sequence", "sequence", NULL, NULL);
	obs_source_filter_add(src, key);

	struct frame fr;
	frame_init(&fr, seq_data.w, seq_data.h);

	/* Settle the model on the first frame, as a camera would have run
	 * before the move starts. */
	render_for(&fr, src, 3.0);

	const uint64_t period = 1000000000ULL / 30ULL;
	uint64_t next = os_gettime_ns();
	for (int i = 0; i < seq_data.count; i++) {
		os_atomic_set_long(&seq_data.current, i);
		render(&fr, src);
		char name[64];
		snprintf(name, sizeof(name), "seq/k%03d.png", i);
		save(&fr, out, name);
		next += period;
		os_sleepto_ns(next);
	}
	printf("played %d %ux%u frames at 30 fps\n", seq_data.count, seq_data.w, seq_data.h);

	frame_free(&fr);
	obs_source_filter_remove(src, key);
	obs_source_release(src);
	obs_enter_graphics();
	for (int i = 0; i < seq_data.count; i++)
		gs_texture_destroy(seq_data.tex[i]);
	obs_leave_graphics();
	free(seq_data.tex);
	return 0;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 4) {
			fprintf(stderr, "usage: %s obs-power-blur.plugin image out_dir [sequence_dir]\n", argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *image = argv[2], *out = argv[3];
		const char *seq = argc > 4 ? argv[4] : NULL;
		if (!start_obs(plugin, out))
			return 1;

		obs_source_t *src = make_image("image", image);
		obs_data_t *ks = obs_data_create();
		obs_source_t *key = src ? add_filter(src, "depth_key_filter", "depth key", ks) : NULL;
		if (!src || !key) {
			fprintf(stderr, "could not create the image source or the filter\n");
			return 1;
		}

		struct frame fr;
		frame_init(&fr, obs_source_get_width(src), obs_source_get_height(src));
		printf("image %ux%u\n", fr.w, fr.h);

		/* 1. Still. The model loads on its own thread. */
		render_for(&fr, src, 12.0);
		save(&fr, out, "k1-result-auto.png");
		obs_data_set_int(ks, "view", 1);
		set_and_save(&fr, src, key, ks, out, "k2-matte-auto.png");
		obs_data_set_int(ks, "view", 2);
		set_and_save(&fr, src, key, ks, out, "k3-overlay-auto.png");

		obs_data_set_int(ks, "view", 0);
		obs_data_set_double(ks, "behind_subject", 35.0);
		set_and_save(&fr, src, key, ks, out, "k4-result-auto-behind35.png");

		obs_data_set_bool(ks, "auto_cutoff", false);
		obs_data_set_double(ks, "cutoff", 55.0);
		set_and_save(&fr, src, key, ks, out, "k5-result-manual55.png");

		obs_data_set_bool(ks, "auto_cutoff", true);
		obs_data_set_double(ks, "behind_subject", 15.0);
		obs_data_set_double(ks, "choke", 6.0);
		obs_data_set_double(ks, "softness", 8.0);
		set_and_save(&fr, src, key, ks, out, "k6-result-shrink6-soft8.png");

		obs_data_set_double(ks, "choke", 0.0);
		obs_data_set_double(ks, "softness", 2.0);
		obs_data_set_double(ks, "edge_refine", 0.0);
		obs_data_set_int(ks, "view", 1);
		set_and_save(&fr, src, key, ks, out, "k7-matte-edge0.png");
		obs_data_set_double(ks, "edge_refine", 100.0);
		set_and_save(&fr, src, key, ks, out, "k8-matte-edge100.png");
		obs_data_set_double(ks, "edge_refine", 50.0);
		obs_data_set_int(ks, "view", 0);
		obs_source_update(key, ks);

		/* 2. In a scene over a solid colour layer. */
		{
			obs_scene_t *scene = obs_scene_create("scene");
			obs_data_t *cs = obs_data_create();
			obs_data_set_int(cs, "color", 0xFFB0602A); /* ABGR: a blue */
			obs_data_set_int(cs, "width", 1920);
			obs_data_set_int(cs, "height", 1080);
			obs_source_t *color = obs_source_create("color_source_v3", "backdrop", cs, NULL);
			obs_data_release(cs);
			obs_sceneitem_t *back = obs_scene_add(scene, color);
			obs_sceneitem_t *item = obs_scene_add(scene, src);
			struct vec2 bounds;
			vec2_set(&bounds, 1920.0f, 1080.0f);
			obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
			obs_sceneitem_set_bounds(item, &bounds);

			struct frame sf;
			frame_init(&sf, 1920, 1080);
			obs_source_t *ss = obs_scene_get_source(scene);
			render_for(&sf, ss, 1.0);
			save(&sf, out, "k9-scene-over-colour.png");
			frame_free(&sf);
			/* Empty the scene now: its own destroy runs later on a
			 * libobs thread and can race shutdown. */
			obs_sceneitem_remove(item);
			obs_sceneitem_remove(back);
			obs_source_release(color);
			obs_scene_release(scene);
		}

		/* 3. Cost of one frame. */
		const int n = 150;
		printf("cost per %ux%u frame, median of %d:\n", fr.w, fr.h, n);
		obs_source_set_enabled(key, false);
		render_for(&fr, src, 0.3);
		print_cost("no filter", measure(&fr, src, n));

		obs_data_t *bs = obs_data_create();
		obs_source_t *blur = add_filter(src, "depth_blur_filter", "depth blur", bs);
		render_for(&fr, src, 3.0);
		print_cost("Depth Blur", measure(&fr, src, n));

		obs_source_set_enabled(blur, false);
		obs_source_set_enabled(key, true);
		render_for(&fr, src, 1.0);
		print_cost("Depth Key (defaults)", measure(&fr, src, n));
		obs_data_set_double(ks, "softness", 0.0);
		obs_source_update(key, ks);
		print_cost("Depth Key (softness 0)", measure(&fr, src, n));
		obs_data_set_double(ks, "softness", 2.0);
		obs_source_update(key, ks);

		obs_source_set_enabled(blur, true);
		render_for(&fr, src, 2.0);
		print_cost("Blur + Key, one source", measure(&fr, src, n));
		render_for(&fr, src, 0.3);
		save(&fr, out, "k10-key-then-blur.png");
		print_status("Depth Blur", blur);
		print_status("Depth Key", key);
		/* Again, to see how much the order of the runs moves the numbers
		 * (the GPU clocks up as it gets busier). */
		obs_source_set_enabled(blur, false);
		render_for(&fr, src, 0.5);
		print_cost("Depth Key again", measure(&fr, src, n));
		obs_source_set_enabled(blur, true);
		obs_source_set_enabled(key, false);
		render_for(&fr, src, 0.5);
		print_cost("Depth Blur again", measure(&fr, src, n));
		obs_source_set_enabled(key, true);

		/* Same picture as a second source, so each filter gets its own
		 * model, for comparison. */
		obs_source_set_enabled(key, false);
		obs_source_t *src2 = make_image("image 2", image);
		obs_data_t *ks2 = obs_data_create();
		obs_source_t *key2 = add_filter(src2, "depth_key_filter", "depth key 2", ks2);
		struct frame fr2;
		frame_init(&fr2, fr.w, fr.h);
		uint64_t end = os_gettime_ns() + 8000000000ULL;
		while (os_gettime_ns() < end) {
			render(&fr, src);
			render(&fr2, src2);
			os_sleep_ms(16);
		}
		printf("two sources, one depth filter each (two models running):\n");
		print_status("Depth Blur on A", blur);
		print_status("Depth Key on B", key2);
		obs_source_filter_remove(src2, key2);
		obs_source_release(key2);
		obs_data_release(ks2);
		frame_free(&fr2);
		obs_source_release(src2);

		obs_source_filter_remove(src, blur);
		obs_source_release(blur);
		obs_data_release(bs);
		obs_source_set_enabled(key, true);

		/* 4. Moving sequence, through a fresh Depth Key with defaults. */
		int status = 0;
		if (seq) {
			obs_data_t *qs = obs_data_create();
			obs_source_t *qkey = obs_source_create("depth_key_filter", "depth key seq", qs, NULL);
			status = play_sequence(qkey, seq, out);
			obs_source_release(qkey);
			obs_data_release(qs);
		}

		obs_data_release(ks);
		frame_free(&fr);
		obs_source_filter_remove(src, key);
		obs_source_release(key);
		obs_source_release(src);
		obs_shutdown();
		return status;
	}
}
