/*
 * OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
 * GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Effect check harness for the OBS Fang Effects shaders.
 *
 * Runs a .effect file through the real libobs effect parser and the real
 * OpenGL shader translator from an obs-studio source checkout, without a GPU
 * or a running OBS. Each translated GLSL stage and the raw HLSL-style text
 * libobs hands to the graphics backend are written to an output folder so
 * check.sh can compile them with glslangValidator.
 *
 * The graphics calls the parser makes are stubbed below. Built by check.sh.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <util/platform.h>
#include <util/bmem.h>
#include <util/dstr.h>
#include <graphics/effect.h>
#include <graphics/effect-parser.h>
#include "gl-shaderparser.h"

static int counter = 0;
static int failures = 0;
static const char *out_dir;

static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		fprintf(stderr, "cannot write %s\n", path);
		failures++;
		return;
	}
	fputs(text, f);
	fclose(f);
}

static void *translate(const char *shader, const char *file, enum gs_shader_type type)
{
	const char *ext = type == GS_SHADER_VERTEX ? "vert" : "frag";
	struct gl_shader_parser glsp;
	char path[1024];

	gl_shader_parser_init(&glsp, type);
	bool ok = gl_shader_parse(&glsp, shader, file);

	char *errs = error_data_buildstring(&glsp.parser.cfp.error_list);
	if (errs && *errs)
		fprintf(stderr, "translator messages (%s):\n%s\n", ext, errs);
	bfree(errs);

	if (!ok) {
		failures++;
		gl_shader_parser_free(&glsp);
		return NULL;
	}

	snprintf(path, sizeof(path), "%s/%02d.%s", out_dir, counter, ext);
	write_file(path, glsp.gl_string.array);
	snprintf(path, sizeof(path), "%s/%02d.%s.raw", out_dir, counter, ext);
	write_file(path, shader);
	counter++;

	gl_shader_parser_free(&glsp);

	static int dummy_shader;
	return &dummy_shader;
}

/* --- Stubs for what the parser calls in the graphics subsystem ----------- */

const char *gs_preprocessor_name(void)
{
	return "_OPENGL";
}

gs_shader_t *gs_vertexshader_create(const char *shader, const char *file, char **error_string)
{
	(void)error_string;
	return translate(shader, file, GS_SHADER_VERTEX);
}

gs_shader_t *gs_pixelshader_create(const char *shader, const char *file, char **error_string)
{
	(void)error_string;
	return translate(shader, file, GS_SHADER_PIXEL);
}

gs_eparam_t *gs_effect_get_param_by_name(const gs_effect_t *effect, const char *name)
{
	for (size_t i = 0; i < effect->params.num; i++) {
		if (strcmp(effect->params.array[i].name, name) == 0)
			return &effect->params.array[i];
	}
	return NULL;
}

gs_sparam_t *gs_shader_get_param_by_name(gs_shader_t *shader, const char *name)
{
	(void)shader;
	(void)name;
	static int dummy_param;
	return (gs_sparam_t *)&dummy_param;
}

bool obs_get_video_info(struct obs_video_info *ovi)
{
	(void)ovi;
	return false;
}

void os_breakpoint(void)
{
	abort();
}

void os_oom(void)
{
	abort();
}

uint64_t os_gettime_ns(void)
{
	return 0;
}

int os_mkdir(const char *path)
{
	(void)path;
	return -1;
}

int os_safe_replace(const char *target, const char *from, const char *backup)
{
	(void)target;
	(void)from;
	(void)backup;
	return -1;
}

/* ------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <file.effect> <out-dir>\n", argv[0]);
		return 2;
	}
	out_dir = argv[2];

	char *src = os_quick_read_utf8_file(argv[1]);
	if (!src) {
		fprintf(stderr, "cannot read %s\n", argv[1]);
		return 2;
	}

	struct gs_effect *effect = bzalloc(sizeof(*effect));
	struct effect_parser ep;
	ep_init(&ep);

	bool ok = ep_parse(&ep, effect, src, argv[1]);

	char *errs = error_data_buildstring(&ep.cfp.error_list);
	if (errs && *errs)
		fprintf(stderr, "effect parser messages:\n%s\n", errs);
	bfree(errs);

	printf("ep_parse: %s, shader stages: %d, translator failures: %d, techniques: %zu\n", ok ? "ok" : "FAILED",
	       counter, failures, effect->techniques.num);
	for (size_t i = 0; i < effect->techniques.num; i++)
		printf("  technique %s (%zu pass)\n", effect->techniques.array[i].name,
		       effect->techniques.array[i].passes.num);

	return (ok && !failures) ? 0 : 1;
}
