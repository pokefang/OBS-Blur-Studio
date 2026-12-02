/*
 * Headless tests of the Person Key, without the OBS app.
 *
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir person still
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir person lag sequence_dir
 *   tools/depth-e2e/run.sh build/obs-power-blur.plugin image.png out_dir person contain sequence_dir
 *
 * still: keys the image with the defaults and saves the Result (RGBA with
 *   real alpha), Matte and Overlay views, then the Matte with the subject
 *   lock off, with Faster edges, with Edge refine off, and with a safety
 *   box, and Depth Blur with and without "Keep the person sharp". Prints
 *   the status lines and the cost of a frame.
 *
 * lag: a tools/person-seg/make_person_seq.py folder (a person sliding over
 *   a room, then a cut to the mirror image). For each setup below a fresh
 *   filter in its Matte view (Depth Blur: Depth map) plays the sequence
 *   frame exact, one frame per tick of OBS's 30 fps video thread, after the
 *   model has settled on the first frame.
 *   Every frame is kept, scaled to 640x360 and one channel, in
 *   <setup>/masks_640x360.u8, for tools/person-seg/measure.py. Prints the
 *   render thread time per frame (median, worst) and the status line.
 *   Then switches a Depth Blur between its own depth and the person
 *   outline while playing, and prints the worst render thread frame.
 *
 * contain: a tools/person-seg/make_contain_seq.py folder (the person still,
 *   a distractor off to the side moving in and away). Plays it through the
 *   Person Key with the subject lock on and off (and the safety box), and
 *   keeps every matte as above; tools/person-seg/contain-measure.py scores
 *   them and, with --sheet, saves a contact sheet PNG.
 *
 * align: the same kind of sequence as lag, through the Person Key's Result
 *   view with and without "Line up video with the cutout", and Depth Blur
 *   with the person outline lined up. Every frame is kept as RGBA at
 *   640x360 in <setup>/rgba_640x360.u8; tools/person-seg/align-measure.py
 *   finds which input frame each output picture is (the delay) and how far
 *   the cutout's alpha is from that frame's true outline.
 *
 * Uses its own empty config folder, so it never touches the OBS profile.
 */

#include "e2e-common.h"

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

/* Renders until the status line reports a time per matte. */
static double wait_matte(struct frame *fr, obs_source_t *src, obs_source_t *filter, double limit)
{
	const uint64_t t0 = os_gettime_ns();
	render_for(fr, src, 0.05);
	for (;;) {
		obs_properties_t *props = obs_source_properties(filter);
		obs_property_t *p = obs_properties_get(props, "status");
		const char *text = p ? obs_property_description(p) : "";
		const bool running = strstr(text, "per matte") || strstr(text, "per depth map");
		obs_properties_destroy(props);
		const double s = (double)(os_gettime_ns() - t0) / 1e9;
		if (running)
			return s;
		if (s > limit)
			return -1.0;
		render_for(fr, src, 0.25);
	}
}

static void save_view(struct frame *fr, obs_source_t *src, obs_source_t *filter, obs_data_t *fs, const char *out,
		      const char *name)
{
	obs_source_update(filter, fs);
	render_for(fr, src, 1.0);
	save(fr, out, name);
}

static int run_still(const char *image, const char *out)
{
	obs_source_t *src = make_image("still", image);
	if (!src || !obs_source_get_width(src)) {
		fprintf(stderr, "could not load %s\n", image);
		return 1;
	}
	struct frame fr;
	frame_init(&fr, obs_source_get_width(src), obs_source_get_height(src));

	obs_data_t *fs = obs_data_create();
	obs_source_t *key = obs_source_create("person_key_filter", "person key", fs, NULL);
	obs_source_filter_add(src, key);
	printf("person model running after %.1f s\n", wait_matte(&fr, src, key, 600.0));
	render_for(&fr, src, 1.5);
	print_status("person key", key);
	print_cost("person key", measure(&fr, src, 60));

	save_view(&fr, src, key, fs, out, "person-result.png");
	obs_data_set_int(fs, "view", 1);
	save_view(&fr, src, key, fs, out, "person-matte.png");
	obs_data_set_int(fs, "view", 2);
	save_view(&fr, src, key, fs, out, "person-overlay.png");
	obs_data_set_int(fs, "view", 1);
	obs_data_set_bool(fs, "subject_lock", false);
	save_view(&fr, src, key, fs, out, "person-matte-nolock.png");
	obs_data_set_bool(fs, "subject_lock", true);
	obs_data_set_bool(fs, "edge_snap", true);
	save_view(&fr, src, key, fs, out, "person-matte-snap.png");
	obs_data_set_bool(fs, "edge_snap", false);
	obs_data_set_double(fs, "edge_refine", 0.0);
	save_view(&fr, src, key, fs, out, "person-matte-noedge.png");
	obs_data_set_double(fs, "edge_refine", 100.0);
	obs_data_set_bool(fs, "safety_box", true);
	obs_data_set_int(fs, "shape", 1);
	obs_data_set_double(fs, "width", 40.0);
	obs_data_set_double(fs, "height", 90.0);
	obs_data_set_int(fs, "view", 2);
	save_view(&fr, src, key, fs, out, "person-overlay-box.png");

	obs_source_filter_remove(src, key);
	obs_source_release(key);
	obs_data_release(fs);

	/* Depth Blur, plain and keeping the person sharp. */
	obs_data_t *bs = obs_data_create();
	obs_data_set_double(bs, "max_blur", 40.0);
	obs_source_t *blur = obs_source_create("depth_blur_filter", "depth blur", bs, NULL);
	obs_source_filter_add(src, blur);
	printf("depth model running after %.1f s\n", wait_matte(&fr, src, blur, 600.0));
	save_view(&fr, src, blur, bs, out, "blur-depth.png");
	print_cost("depth blur", measure(&fr, src, 60));
	obs_data_set_bool(bs, "person_sharp", true);
	obs_source_update(blur, bs);
	render_for(&fr, src, 3.0);
	save(&fr, out, "blur-person.png");
	print_status("depth blur", blur);
	print_cost("depth blur + person", measure(&fr, src, 60));
	obs_source_filter_remove(src, blur);
	obs_source_release(blur);
	obs_data_release(bs);

	frame_free(&fr);
	obs_source_release(src);
	return 0;
}

struct setup {
	const char *name;
	const char *filter;
	bool lock;
	bool zone;
	bool snap;
	bool box;
	bool align; /* Result view with Line up video with the cutout */
	bool result; /* Result view, keeping colour and alpha */
};

/* 4 keeps every frame as RGBA (rgba_640x360.u8) instead of one channel. */
static int keep_channels = 1;

static int cmp_d(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

/* Plays the loaded sequence through `filter` and keeps every frame's first
 * channel at 640x360. Returns the worst render thread time. */
static double play(const char *out, const char *name, obs_source_t *src, obs_source_t *filter,
		   void (*mid)(obs_source_t *filter, int frame))
{
	char dir[1024], path[1100];
	snprintf(dir, sizeof(dir), "%s/%s", out, name);
	os_mkdirs(dir);

	struct frame fr;
	frame_init(&fr, seq_data.w, seq_data.h);
	const uint32_t ow = 640, oh = 360;
	const int total = seq_data.count;
	const uint32_t ch = (uint32_t)keep_channels;
	uint8_t *kept = calloc((size_t)total * ow * oh * ch, 1);
	double *cpu = calloc((size_t)total, sizeof(double));

	log_run = name;
	os_atomic_set_long(&log_frame, -1);
	os_atomic_set_long(&seq_data.current, 0);
	printf("%s: model running after %.1f s\n", name, wait_matte(&fr, src, filter, 600.0));
	render_for(&fr, src, 3.0);

	/* One render per video frame, right after the video thread's tick, as
	 * OBS itself renders. A loop on its own 30 fps clock drifts against
	 * the video frame time, so now and then two renders share one frame
	 * time; the second does not feed the model (only one render per frame
	 * time does), and the matte shows a frame later for a while. */
	uint64_t tick = obs_get_video_frame_time();
	for (int i = 0; i < total; i++) {
		while (obs_get_video_frame_time() == tick)
			os_sleep_ms(1);
		tick = obs_get_video_frame_time();
		if (mid)
			mid(filter, i);
		os_atomic_set_long(&seq_data.current, i);
		os_atomic_set_long(&log_frame, i);
		obs_enter_graphics();
		draw_once(&fr, src, &cpu[i]);
		gs_stage_texture(fr.stage, gs_texrender_get_texture(fr.tr));
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(fr.stage, &data, &linesize)) {
			uint8_t *dst = kept + (size_t)i * ow * oh * ch;
			for (uint32_t y = 0; y < oh; y++) {
				const uint32_t sy = y * fr.h / oh;
				for (uint32_t x = 0; x < ow; x++)
					for (uint32_t c = 0; c < ch; c++)
						dst[((size_t)y * ow + x) * ch + c] =
							data[(size_t)sy * linesize + (size_t)(x * fr.w / ow) * 4 + c];
			}
			gs_stagesurface_unmap(fr.stage);
		}
		obs_leave_graphics();
	}
	os_atomic_set_long(&log_frame, -1);
	print_status(name, filter);

	snprintf(path, sizeof(path), ch == 4 ? "%s/rgba_%ux%u.u8" : "%s/masks_%ux%u.u8", dir, ow, oh);
	FILE *raw = fopen(path, "wb");
	fwrite(kept, (size_t)ow * oh * ch, (size_t)total, raw);
	fclose(raw);
	free(kept);

	double worst = 0.0;
	for (int i = 0; i < total; i++)
		worst = cpu[i] > worst ? cpu[i] : worst;
	qsort(cpu, (size_t)total, sizeof(double), cmp_d);
	printf("%s: render thread per frame median %.2f ms, p99 %.2f ms, worst %.2f ms\n", name, cpu[total / 2],
	       cpu[total * 99 / 100], worst);
	free(cpu);
	frame_free(&fr);
	return worst;
}

static obs_source_t *make_filter(const struct setup *su)
{
	obs_data_t *fs = obs_data_create();
	obs_data_set_int(fs, "view", su->align || su->result ? 0 : 1);
	obs_data_set_bool(fs, "line_up", su->align);
	if (strcmp(su->filter, "depth_blur_filter") == 0) {
		obs_data_set_bool(fs, "person_sharp", true);
		obs_data_set_double(fs, "max_blur", 30.0);
	}
	if (strcmp(su->filter, "person_key_filter") == 0) {
		obs_data_set_bool(fs, "subject_lock", su->lock);
		obs_data_set_bool(fs, "subject_zone", su->zone);
		obs_data_set_bool(fs, "edge_snap", su->snap);
		obs_data_set_bool(fs, "safety_box", su->box);
		/* A box around the left two thirds, where the person stands. */
		obs_data_set_double(fs, "center_x", 40.0);
		obs_data_set_double(fs, "width", 60.0);
	} else if (strcmp(su->filter, "depth_key_filter") == 0) {
		/* Depth Key defaults, Matte view. */
	} else {
		/* Depth Blur: the Depth map view. */
	}
	obs_source_t *f = obs_source_create(su->filter, su->name, fs, NULL);
	obs_data_release(fs);
	return f;
}

static double run_setup(const char *out, const struct setup *su)
{
	obs_source_t *src = obs_source_create("e2e_sequence", su->name, NULL, NULL);
	obs_source_t *filter = make_filter(su);
	obs_source_filter_add(src, filter);
	const double worst = play(out, su->name, src, filter, NULL);
	obs_source_filter_remove(src, filter);
	obs_source_release(filter);
	obs_source_release(src);
	return worst;
}

/* Depth Blur switching between plain depth and the person outline every
 * second while it plays: the person model loads, runs and stops again. */
static void switch_person(obs_source_t *filter, int frame)
{
	if (frame % 30 != 0)
		return;
	obs_data_t *fs = obs_source_get_settings(filter);
	obs_data_set_bool(fs, "person_sharp", (frame / 30) % 2 == 1);
	obs_source_update(filter, fs);
	obs_data_release(fs);
}

static int run_lag(const char *seq, const char *out)
{
	if (!load_sequence(seq))
		return 1;
	const struct setup setups[] = {
		{"person-lock", "person_key_filter", true, true, false, false},
		{"person-nolock", "person_key_filter", false, false, false, false},
		{"person-regions", "person_key_filter", true, false, false, false},
		{"person-snap", "person_key_filter", true, true, true, false},
		{"depth-key", "depth_key_filter", false, false, false, false},
	};
	double worst = 0.0;
	for (size_t i = 0; i < sizeof(setups) / sizeof(setups[0]); i++) {
		const double w = run_setup(out, &setups[i]);
		worst = w > worst ? w : worst;
	}

	/* Model switching while playing. */
	obs_source_t *src = obs_source_create("e2e_sequence", "switch", NULL, NULL);
	obs_data_t *bs = obs_data_create();
	obs_data_set_double(bs, "max_blur", 30.0);
	obs_source_t *blur = obs_source_create("depth_blur_filter", "blur-switch", bs, NULL);
	obs_data_release(bs);
	obs_source_filter_add(src, blur);
	const double w = play(out, "blur-switch", src, blur, switch_person);
	worst = w > worst ? w : worst;
	obs_source_filter_remove(src, blur);
	obs_source_release(blur);
	obs_source_release(src);

	printf("worst render thread frame over every run: %.2f ms\n", worst);
	free_sequence();
	return 0;
}

/* Line up video with the cutout: the Result view, colour and alpha kept,
 * with and without it, and Depth Blur with the person outline lined up. */
static int run_align(const char *seq, const char *out)
{
	if (!load_sequence(seq))
		return 1;
	keep_channels = 4;
	const struct setup setups[] = {
		{"align-on", "person_key_filter", true, true, false, false, true, true},
		{"align-off", "person_key_filter", true, true, false, false, false, true},
		{"blur-align", "depth_blur_filter", false, false, false, false, true, true},
	};
	double worst = 0.0;
	for (size_t i = 0; i < sizeof(setups) / sizeof(setups[0]); i++) {
		const double w = run_setup(out, &setups[i]);
		worst = w > worst ? w : worst;
	}
	printf("worst render thread frame over every run: %.2f ms\n", worst);
	keep_channels = 1;
	free_sequence();
	return 0;
}

static int run_contain(const char *seq, const char *out)
{
	if (!load_sequence(seq))
		return 1;
	const struct setup setups[] = {
		{"lock-off", "person_key_filter", false, false, false, false},
		{"lock-regions", "person_key_filter", true, false, false, false},
		{"lock-on", "person_key_filter", true, true, false, false},
		{"lock-on-box", "person_key_filter", true, true, false, true},
	};
	double worst = 0.0;
	for (size_t i = 0; i < sizeof(setups) / sizeof(setups[0]); i++) {
		const double w = run_setup(out, &setups[i]);
		worst = w > worst ? w : worst;
	}
	printf("worst render thread frame over every run: %.2f ms\n", worst);
	free_sequence();
	return 0;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 5) {
			fprintf(stderr, "usage: %s obs-power-blur.plugin image out_dir still|lag|contain|align [sequence_dir]\n",
				argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *image = argv[2], *out = argv[3], *mode = argv[4];
		log_t0 = os_gettime_ns();
		base_set_log_handler(log_handler, NULL);
		if (!start_obs(plugin, out))
			return 1;

		int r = 2;
		if (strcmp(mode, "still") == 0)
			r = run_still(image, out);
		else if (strcmp(mode, "lag") == 0 && argc > 5)
			r = run_lag(argv[5], out);
		else if (strcmp(mode, "contain") == 0 && argc > 5)
			r = run_contain(argv[5], out);
		else if (strcmp(mode, "align") == 0 && argc > 5)
			r = run_align(argv[5], out);
		else
			fprintf(stderr, "unknown mode %s\n", mode);

		obs_shutdown();
		return r;
	}
}
