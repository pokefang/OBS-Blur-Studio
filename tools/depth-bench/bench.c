/*
 * Latency bench for the depth model, without OBS.
 *
 *   tools/depth-bench/run.sh [path/to/Model.mlmodelc]
 *
 * Loads the model once per compute unit choice, runs a few warm up frames,
 * then times `RUNS` frames at the model's fixed input size.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../../src/depth-model.h"

#define WARMUP 5
#define RUNS 50

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int cmp(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s Model.mlmodelc\n", argv[0]);
		return 2;
	}

	static const struct {
		enum pb_compute_units units;
		const char *name;
	} modes[] = {
		{PB_COMPUTE_NEURAL_ENGINE, "CPU + Neural Engine"},
		{PB_COMPUTE_GPU, "CPU + GPU"},
		{PB_COMPUTE_ALL, "All compute units"},
		{PB_COMPUTE_CPU, "CPU only"},
	};

	for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
		char err[256] = {0};
		double t0 = now_ms();
		struct pb_depth_model *m = pb_depth_model_create(argv[1], modes[i].units, err, sizeof(err));
		double load = now_ms() - t0;
		if (!m) {
			printf("%-20s load failed: %s\n", modes[i].name, err);
			continue;
		}

		uint32_t w, h;
		pb_depth_model_size(m, &w, &h);
		uint8_t *img = malloc((size_t)w * h * 4);
		float *out = malloc((size_t)w * h * sizeof(float));
		for (size_t p = 0; p < (size_t)w * h * 4; p++)
			img[p] = (uint8_t)(rand() & 0xff);

		bool ok = true;
		for (int r = 0; r < WARMUP; r++)
			ok = ok && pb_depth_model_run(m, img, w * 4, out);

		double t[RUNS];
		for (int r = 0; r < RUNS && ok; r++) {
			double s = now_ms();
			ok = pb_depth_model_run(m, img, w * 4, out);
			t[r] = now_ms() - s;
		}

		if (ok) {
			double sum = 0;
			for (int r = 0; r < RUNS; r++)
				sum += t[r];
			qsort(t, RUNS, sizeof(double), cmp);
			printf("%-20s %ux%u  load %7.1f ms  mean %6.2f ms  median %6.2f ms  p90 %6.2f ms  max %6.2f ms\n",
			       modes[i].name, w, h, load, sum / RUNS, t[RUNS / 2], t[RUNS * 9 / 10], t[RUNS - 1]);
		} else {
			printf("%-20s run failed\n", modes[i].name);
		}

		free(img);
		free(out);
		pb_depth_model_destroy(m);
	}
	return 0;
}
