/*
 * OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
 * GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Headless tests of OBS Fang Effects (Power Blur and Power Key), without the
 * OBS app.
 *
 *   tools/headless-test/run.sh build/obs-fang-effects.plugin image.png out_dir load
 *   tools/headless-test/run.sh build/obs-fang-effects.plugin image.png out_dir still
 *   tools/headless-test/run.sh build/obs-fang-effects.plugin image.png out_dir lag sequence_dir
 *   tools/headless-test/run.sh build/obs-fang-effects.plugin image.png out_dir contain sequence_dir
 *   tools/headless-test/run.sh build/obs-fang-effects.plugin image.png out_dir align sequence_dir
 *
 * load: checks the filters the plugin registers (Power Blur and Power Key,
 *   and not the depth filters earlier versions had), and that settings saved by
 *   earlier versions load unchanged and build their settings view. Exits
 *   non-zero on a failure.
 *
 * still: keys the image with the defaults and saves the Result (RGBA with
 *   real alpha), Matte and Overlay views, then the Matte with the subject
 *   lock off, with Faster edges, with Edge refine off, and with a safety
 *   box. Prints the status line and the cost of a frame.
 *
 * lag: a tools/person-model/make_person_seq.py folder (a person sliding over
 *   a room, then a cut to the mirror image). For each setup below a fresh
 *   filter in its Matte view plays the sequence frame exact, one frame per
 *   tick of OBS's 30 fps video thread, after the model has settled on the
 *   first frame.
 *   Every frame is kept, scaled to 640x360 and one channel, in
 *   <setup>/masks_640x360.u8, for tools/person-model/measure.py. Prints the
 *   render thread time per frame (median, worst) and the status line.
 *
 * contain: a tools/person-model/make_contain_seq.py folder (the person still,
 *   a distractor off to the side moving in and away). Plays it through the
 *   Power Key with the subject lock on and off (and the safety box), and
 *   keeps every matte as above; tools/person-model/contain-measure.py scores
 *   them and, with --sheet, saves a contact sheet PNG.
 *
 * align: the same kind of sequence as lag, through the Power Key's Result
 *   view with and without "Line up video with the cutout". Every frame is
 *   kept as RGBA at 640x360 in <setup>/rgba_640x360.u8; tools/person-model/align-measure.py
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
		const bool running = strstr(text, "per matte") != NULL;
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
	obs_source_t *key = obs_source_create("person_key_filter", "power key", fs, NULL);
	obs_source_filter_add(src, key);
	printf("person model running after %.1f s\n", wait_matte(&fr, src, key, 600.0));
	render_for(&fr, src, 1.5);
	print_status("power key", key);
	print_cost("power key", measure(&fr, src, 60));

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
	if (strcmp(su->filter, "person_key_filter") == 0) {
		obs_data_set_bool(fs, "subject_lock", su->lock);
		obs_data_set_bool(fs, "subject_zone", su->zone);
		obs_data_set_bool(fs, "edge_snap", su->snap);
		obs_data_set_bool(fs, "safety_box", su->box);
		/* A box around the left two thirds, where the person stands. */
		obs_data_set_double(fs, "center_x", 40.0);
		obs_data_set_double(fs, "width", 60.0);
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

static int run_lag(const char *seq, const char *out)
{
	if (!load_sequence(seq))
		return 1;
	const struct setup setups[] = {
		{"person-lock", "person_key_filter", true, true, false, false, false, false},
		{"person-nolock", "person_key_filter", false, false, false, false, false, false},
		{"person-regions", "person_key_filter", true, false, false, false, false, false},
		{"person-snap", "person_key_filter", true, true, true, false, false, false},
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

/* Line up video with the cutout: the Result view, colour and alpha kept,
 * with and without it. */
static int run_align(const char *seq, const char *out)
{
	if (!load_sequence(seq))
		return 1;
	keep_channels = 4;
	const struct setup setups[] = {
		{"align-on", "person_key_filter", true, true, false, false, true, true},
		{"align-off", "person_key_filter", true, true, false, false, false, true},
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
		{"lock-off", "person_key_filter", false, false, false, false, false, false},
		{"lock-regions", "person_key_filter", true, false, false, false, false, false},
		{"lock-on", "person_key_filter", true, true, false, false, false, false},
		{"lock-on-box", "person_key_filter", true, true, false, true, false, false},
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

/* Settings as saved by earlier versions, with every key off its default, so
 * a changed key or a default written over a saved value shows. */
static const char *old_person_key =
	"{\"view\":2,\"subject_lock\":false,\"subject_zone\":false,\"zone_room\":150.0,"
	"\"safety_box\":true,\"box_follow\":true,\"shape\":1,\"center_x\":40.0,\"center_y\":55.0,"
	"\"width\":45.0,\"height\":80.0,\"rotation\":10.0,\"roundness\":30.0,\"feather_inner\":2.0,"
	"\"feather_outer\":7.0,\"softness\":3.5,\"choke\":2.0,\"edge_refine\":60.0,\"edge_snap\":true,"
	"\"line_up\":true,\"line_up_frames\":3}";
static const char *old_power_blur =
	"{\"blur_target\":0,\"blur_type\":1,\"blur_amount\":42.0,\"blur_angle\":30.0,"
	"\"power_window\":true,\"shape\":1,\"center_x\":30.0,\"center_y\":60.0,\"width\":35.0,"
	"\"height\":45.0,\"rotation\":15.0,\"roundness\":25.0,\"feather_inner\":1.0,\"feather_outer\":9.0,"
	"\"invert\":true,\"outline\":2}";

/* Prints the settings view as OBS would show it: groups with what is in
 * them, hidden ones marked. */
static void print_props(obs_properties_t *props, int depth)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		printf("  %*s%s%s\n", depth * 4, "", obs_property_name(p), obs_property_visible(p) ? "" : " (hidden)");
		if (obs_property_get_type(p) == OBS_PROPERTY_GROUP)
			print_props(obs_property_group_content(p), depth + 1);
	}
}

static void print_view(const char *label, obs_properties_t *props)
{
	printf("  %s settings view:\n", label);
	print_props(props, 1);
}

/* The view of `f` after setting `key` to `on`, the way ticking it does. */
static obs_properties_t *view_with(obs_source_t *f, const char *key, bool on)
{
	obs_data_t *s = obs_source_get_settings(f);
	obs_data_set_bool(s, key, on);
	obs_data_release(s);
	return obs_source_properties(f);
}

static bool visible(obs_properties_t *props, const char *name)
{
	obs_property_t *p = obs_properties_get(props, name);
	return p && obs_property_visible(p);
}

/* Clicks button `name` in a fresh view of `f`, then lets the update run. */
static void click(obs_source_t *f, const char *name)
{
	obs_properties_t *props = obs_source_properties(f);
	obs_property_button_clicked(obs_properties_get(props, name), f);
	obs_properties_destroy(props);
	os_sleep_ms(200);
}

#define EXPECT(cond, what)                                    \
	do {                                                  \
		if (cond) {                                   \
			printf("ok %s\n", what);              \
		} else {                                      \
			printf("FAIL %s\n", what);            \
			fails++;                              \
		}                                             \
	} while (0)

/* The settings view: what shows by default, what Advanced and the groups
 * show and hide, and the preset and reset buttons. */
static int check_views(void)
{
	int fails = 0;

	obs_source_t *pb = obs_source_create("power_blur_filter", "pb view", NULL, NULL);
	obs_properties_t *props = obs_source_properties(pb);
	print_view("power_blur_filter (defaults)", props);
	EXPECT(!visible(props, "shape") && !visible(props, "advanced"),
	       "Power Blur: window off hides its settings and Advanced");
	obs_properties_destroy(props);
	props = view_with(pb, "power_window", true);
	EXPECT(visible(props, "shape") && visible(props, "feather_outer") && visible(props, "advanced") &&
		       !visible(props, "rotation") && !visible(props, "outline"),
	       "Power Blur: window on shows the shape, Advanced closed hides rotation and outline");
	obs_properties_destroy(props);
	props = view_with(pb, "advanced", true);
	print_view("power_blur_filter (window on, advanced on)", props);
	EXPECT(visible(props, "rotation") && visible(props, "roundness") && visible(props, "feather_inner") &&
		       visible(props, "outline"),
	       "Power Blur: Advanced shows rotation, roundness, inner feather and outline");
	obs_properties_destroy(props);

	obs_data_t *s = obs_source_get_settings(pb);
	obs_data_set_bool(s, "power_window", false);
	obs_data_set_double(s, "blur_amount", 33.0);
	obs_data_release(s);
	click(pb, "preset_vignette");
	s = obs_source_get_settings(pb);
	EXPECT(obs_data_get_bool(s, "power_window") && obs_data_get_bool(s, "invert") &&
		       obs_data_get_int(s, "shape") == 1 && obs_data_get_double(s, "width") == 90.0 &&
		       obs_data_get_double(s, "blur_amount") == 33.0,
	       "Power Blur: Blur vignette sets an inverted oval and keeps the amount");
	obs_data_release(s);
	click(pb, "preset_spot");
	s = obs_source_get_settings(pb);
	EXPECT(obs_data_get_bool(s, "power_window") && !obs_data_get_bool(s, "invert") &&
		       obs_data_get_double(s, "width") == 20.0,
	       "Power Blur: Spot blur sets a small circle blurred inside");
	obs_data_set_bool(s, "advanced", true);
	obs_data_release(s);
	click(pb, "reset");
	s = obs_source_get_settings(pb);
	EXPECT(!obs_data_get_bool(s, "power_window") && obs_data_get_double(s, "blur_amount") == 20.0 &&
		       obs_data_get_double(s, "width") == 50.0 && obs_data_get_bool(s, "advanced"),
	       "Power Blur: Reset restores the defaults and leaves Advanced as it was");
	obs_data_release(s);
	obs_source_release(pb);

	obs_source_t *pk = obs_source_create("person_key_filter", "pk view", NULL, NULL);
	props = obs_source_properties(pk);
	print_view("person_key_filter (defaults)", props);
	EXPECT(visible(props, "status") && visible(props, "softness") && visible(props, "choke") &&
		       visible(props, "subject_zone") && !visible(props, "shape") && !visible(props, "edge_refine") &&
		       !visible(props, "line_up_frames"),
	       "Power Key: defaults show the edge and lock, hide the box shape and advanced settings");
	obs_properties_destroy(props);
	obs_data_t *k = obs_source_get_settings(pk);
	obs_data_set_bool(k, "safety_box", true);
	obs_data_set_bool(k, "line_up", true);
	obs_data_release(k);
	props = view_with(pk, "advanced", true);
	print_view("person_key_filter (box on, lined up, advanced on)", props);
	EXPECT(visible(props, "shape") && visible(props, "rotation") && visible(props, "edge_refine") &&
		       visible(props, "line_up_frames") && visible(props, "line_up_status") && !visible(props, "edge_snap"),
	       "Power Key: Advanced shows edge refine, hold back and the box rotation; Faster edges hides while lined up");
	obs_properties_destroy(props);

	k = obs_source_get_settings(pk);
	obs_data_set_double(k, "softness", 6.0);
	obs_data_set_double(k, "choke", -3.0);
	obs_data_set_double(k, "edge_refine", 40.0);
	obs_data_set_int(k, "view", 2);
	obs_data_release(k);
	click(pk, "reset_edges");
	k = obs_source_get_settings(pk);
	EXPECT(obs_data_get_double(k, "softness") == 1.5 && obs_data_get_double(k, "choke") == 0.0 &&
		       obs_data_get_double(k, "edge_refine") == 100.0 && obs_data_get_int(k, "view") == 2 &&
		       obs_data_get_bool(k, "safety_box"),
	       "Power Key: Reset edges resets the edge settings only");
	obs_data_release(k);
	obs_source_release(pk);
	return fails;
}

/* Creates `id` from `json` and checks every saved value comes back as is,
 * and that its settings view builds. Returns the number of failures. */
static int check_saved(const char *id, const char *json)
{
	int fails = 0;
	obs_data_t *saved = obs_data_create_from_json(json);
	obs_source_t *f = obs_source_create(id, "saved", saved, NULL);
	if (!f) {
		printf("FAIL %s: could not create from saved settings\n", id);
		obs_data_release(saved);
		return 1;
	}
	obs_data_t *now = obs_source_get_settings(f);
	for (obs_data_item_t *item = obs_data_first(saved); item; obs_data_item_next(&item)) {
		const char *key = obs_data_item_get_name(item);
		bool same;
		switch (obs_data_item_gettype(item)) {
		case OBS_DATA_BOOLEAN:
			same = obs_data_get_bool(now, key) == obs_data_item_get_bool(item);
			break;
		case OBS_DATA_NUMBER:
			same = obs_data_get_double(now, key) == obs_data_item_get_double(item);
			break;
		default:
			same = true;
		}
		if (!same) {
			printf("FAIL %s: saved %s did not load as saved\n", id, key);
			fails++;
		}
	}
	obs_properties_t *props = obs_source_properties(f);
	if (!props) {
		printf("FAIL %s: no settings view\n", id);
		fails++;
	} else {
		print_view(id, props);
		obs_properties_destroy(props);
	}
	obs_data_release(now);
	obs_source_release(f);
	obs_data_release(saved);
	if (!fails)
		printf("ok %s: old saved settings load unchanged\n", id);
	return fails;
}

static int run_load(void)
{
	int fails = 0;
	obs_module_t *mod = obs_get_module("obs-fang-effects");
	if (mod)
		printf("ok module obs-fang-effects loads as \"%s\"\n", obs_get_module_name(mod));
	else
		printf("FAIL module obs-fang-effects is not loaded\n"), fails++;
	const char *want[] = {"power_blur_filter", "person_key_filter"};
	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		const char *name = obs_source_get_display_name(want[i]);
		if (name)
			printf("ok %s registers as \"%s\"\n", want[i], name);
		else
			printf("FAIL %s is not registered\n", want[i]), fails++;
	}
	const char *gone[] = {"depth_blur_filter", "depth_key_filter"};
	for (size_t i = 0; i < sizeof(gone) / sizeof(gone[0]); i++) {
		if (obs_source_get_display_name(gone[i]))
			printf("FAIL %s is still registered\n", gone[i]), fails++;
		else
			printf("ok %s is gone\n", gone[i]);
	}
	fails += check_saved("person_key_filter", old_person_key);
	fails += check_saved("power_blur_filter", old_power_blur);
	fails += check_views();
	printf(fails ? "load: %d failures\n" : "load: all passed\n", fails);
	return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 5) {
			fprintf(stderr, "usage: %s obs-fang-effects.plugin image out_dir load|still|lag|contain|align [sequence_dir]\n",
				argv[0]);
			return 2;
		}
		const char *plugin = argv[1], *image = argv[2], *out = argv[3], *mode = argv[4];
		log_t0 = os_gettime_ns();
		base_set_log_handler(log_handler, NULL);
		if (!start_obs(plugin, out))
			return 1;

		int r = 2;
		if (strcmp(mode, "load") == 0)
			r = run_load();
		else if (strcmp(mode, "still") == 0)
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
