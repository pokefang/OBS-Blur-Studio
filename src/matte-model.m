/*
 * OBS Fang Effects
 * Copyright (C) 2026 Design Buff LLC
 * https://github.com/pokefang/OBS-Fang-Effects
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version, with the additional terms under its section 7 in the
 * file ADDITIONAL-TERMS (keep this notice and the attribution, and give a
 * modified version a different name).
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See COPYING for the full license.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import <Accelerate/Accelerate.h>
#import <CoreML/CoreML.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <stdio.h>
#include <string.h>

#include "matte-model.h"

#if !__has_feature(objc_arc)
#error "matte-model.m needs ARC (-fobjc-arc)"
#endif

/* RobustVideoMatting: besides the image "src", the model takes four
 * recurrent states r1i..r4i and returns alpha "pha" and the next states
 * r1o..r4o. Zero states start a new sequence. */
#define NUM_STATES 4

struct pb_matte_model {
	void *model; /* MLModel, retained through CFBridgingRetain */
	void *input_name;
	void *output_name;
	CVPixelBufferRef input;
	uint32_t width;
	uint32_t height;

	/* MLFeatureValues, retained. `state` is what goes in on the next
	 * frame, `zero` the start of a sequence. */
	void *state[NUM_STATES];
	void *zero[NUM_STATES];
};

static void set_err(char *err, size_t size, NSString *msg)
{
	if (err && size)
		snprintf(err, size, "%s", msg.UTF8String ? msg.UTF8String : "unknown error");
}

static MLComputeUnits to_units(enum pb_compute_units units)
{
	switch (units) {
	case PB_COMPUTE_GPU:
		return MLComputeUnitsCPUAndGPU;
	case PB_COMPUTE_ALL:
		return MLComputeUnitsAll;
	case PB_COMPUTE_CPU:
		return MLComputeUnitsCPUOnly;
	case PB_COMPUTE_NEURAL_ENGINE:
	default:
		if (@available(macOS 13.0, *))
			return MLComputeUnitsCPUAndNeuralEngine;
		return MLComputeUnitsAll;
	}
}

static bool read_output(CVPixelBufferRef buf, uint32_t w, uint32_t h, float *out);

/* ------------------------------------------------------------------------- */
/* Recurrent matte                                                            */

static void set_state(struct pb_matte_model *m, int i, MLFeatureValue *v)
{
	if (m->state[i])
		CFBridgingRelease(m->state[i]);
	m->state[i] = (void *)CFBridgingRetain(v);
}

static bool setup_states(struct pb_matte_model *m, MLModelDescription *desc)
{
	for (int i = 0; i < NUM_STATES; i++) {
		NSString *iname = [NSString stringWithFormat:@"r%di", i + 1];
		NSString *oname = [NSString stringWithFormat:@"r%do", i + 1];
		MLFeatureDescription *d = desc.inputDescriptionsByName[iname];
		if (!d || d.type != MLFeatureTypeMultiArray || !desc.outputDescriptionsByName[oname])
			return false;
		MLMultiArrayConstraint *mc = d.multiArrayConstraint;
		NSError *error = nil;
		MLMultiArray *a = [[MLMultiArray alloc] initWithShape:mc.shape dataType:mc.dataType error:&error];
		if (!a)
			return false;
		const size_t size = mc.dataType == MLMultiArrayDataTypeFloat16 ? 2 : 4;
		if (@available(macOS 12.3, *)) {
			[a getMutableBytesWithHandler:^(void *bytes, NSInteger len, NSArray<NSNumber *> *strides) {
				(void)strides;
				memset(bytes, 0, (size_t)len);
			}];
		} else {
			memset(a.dataPointer, 0, (size_t)a.count * size);
		}
		m->zero[i] = (void *)CFBridgingRetain([MLFeatureValue featureValueWithMultiArray:a]);
		set_state(m, i, (__bridge MLFeatureValue *)m->zero[i]);
	}
	return true;
}

/* One matte step on the image in m->input. Keeps the new states for the
 * next frame. */
static bool matte_run(struct pb_matte_model *m, float *out)
{
	MLModel *model = (__bridge MLModel *)m->model;
	NSString *in_name = (__bridge NSString *)m->input_name;
	NSString *out_name = (__bridge NSString *)m->output_name;

	NSMutableDictionary *feed = [NSMutableDictionary dictionaryWithCapacity:NUM_STATES + 1];
	feed[in_name] = [MLFeatureValue featureValueWithPixelBuffer:m->input];
	for (int i = 0; i < NUM_STATES; i++)
		feed[[NSString stringWithFormat:@"r%di", i + 1]] = (__bridge MLFeatureValue *)m->state[i];

	NSError *error = nil;
	MLDictionaryFeatureProvider *features = [[MLDictionaryFeatureProvider alloc] initWithDictionary:feed
												  error:&error];
	if (!features)
		return false;
	id<MLFeatureProvider> result = [model predictionFromFeatures:features error:&error];
	if (!result)
		return false;

	MLFeatureValue *next[NUM_STATES];
	for (int i = 0; i < NUM_STATES; i++) {
		next[i] = [result featureValueForName:[NSString stringWithFormat:@"r%do", i + 1]];
		if (!next[i] || next[i].type != MLFeatureTypeMultiArray)
			return false;
	}
	CVPixelBufferRef pha = [result featureValueForName:out_name].imageBufferValue;
	if (!pha || !read_output(pha, m->width, m->height, out))
		return false;
	for (int i = 0; i < NUM_STATES; i++)
		set_state(m, i, next[i]);
	return true;
}

struct pb_matte_model *pb_matte_model_create(const char *path, enum pb_compute_units units, char *err,
					     size_t err_size)
{
	@autoreleasepool {
		NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path] isDirectory:YES];
		MLModelConfiguration *config = [[MLModelConfiguration alloc] init];
		config.computeUnits = to_units(units);

		NSError *error = nil;
		MLModel *model = [MLModel modelWithContentsOfURL:url configuration:config error:&error];
		if (!model) {
			set_err(err, err_size, error ? error.localizedDescription : @"could not load the model");
			return NULL;
		}

		/* One image in, and alpha out as the image "pha". */
		MLModelDescription *desc = model.modelDescription;
		MLFeatureDescription *in = nil;
		for (MLFeatureDescription *d in desc.inputDescriptionsByName.allValues)
			if (d.type == MLFeatureTypeImage)
				in = d;
		MLFeatureDescription *out = desc.outputDescriptionsByName[@"pha"];
		if (!in || !out) {
			set_err(err, err_size, @"the model does not take an image and return a matte");
			return NULL;
		}

		MLImageConstraint *ic = in.imageConstraint;
		struct pb_matte_model *m = calloc(1, sizeof(*m));
		m->width = (uint32_t)ic.pixelsWide;
		m->height = (uint32_t)ic.pixelsHigh;

		NSDictionary *attrs = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}};
		CVReturn r = CVPixelBufferCreate(kCFAllocatorDefault, m->width, m->height, kCVPixelFormatType_32BGRA,
						 (__bridge CFDictionaryRef)attrs, &m->input);
		if (r != kCVReturnSuccess) {
			free(m);
			set_err(err, err_size, @"could not create the input buffer");
			return NULL;
		}

		m->model = (void *)CFBridgingRetain(model);
		m->input_name = (void *)CFBridgingRetain(in.name);
		m->output_name = (void *)CFBridgingRetain(out.name);

		if (!setup_states(m, desc)) {
			pb_matte_model_destroy(m);
			set_err(err, err_size, @"the matte model does not have recurrent states r1i..r4i and r1o..r4o");
			return NULL;
		}
		return m;
	}
}

void pb_matte_model_destroy(struct pb_matte_model *m)
{
	if (!m)
		return;
	@autoreleasepool {
		if (m->model)
			CFBridgingRelease(m->model);
		if (m->input_name)
			CFBridgingRelease(m->input_name);
		if (m->output_name)
			CFBridgingRelease(m->output_name);
		if (m->input)
			CVPixelBufferRelease(m->input);
		for (int i = 0; i < NUM_STATES; i++) {
			if (m->state[i])
				CFBridgingRelease(m->state[i]);
			if (m->zero[i])
				CFBridgingRelease(m->zero[i]);
		}
	}
	free(m);
}

void pb_matte_model_reset(struct pb_matte_model *m)
{
	@autoreleasepool {
		for (int i = 0; i < NUM_STATES; i++)
			set_state(m, i, (__bridge MLFeatureValue *)m->zero[i]);
	}
}

void pb_matte_model_size(const struct pb_matte_model *m, uint32_t *width, uint32_t *height)
{
	*width = m->width;
	*height = m->height;
}

static bool read_output(CVPixelBufferRef buf, uint32_t w, uint32_t h, float *out)
{
	if (CVPixelBufferGetWidth(buf) != w || CVPixelBufferGetHeight(buf) != h)
		return false;

	OSType fmt = CVPixelBufferGetPixelFormatType(buf);
	if (CVPixelBufferLockBaseAddress(buf, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
		return false;

	const uint8_t *base = CVPixelBufferGetBaseAddress(buf);
	const size_t stride = CVPixelBufferGetBytesPerRow(buf);
	bool ok = true;

	if (fmt == kCVPixelFormatType_OneComponent16Half) {
		vImage_Buffer src = {(void *)base, h, w, stride};
		vImage_Buffer dst = {out, h, w, w * sizeof(float)};
		ok = vImageConvert_Planar16FtoPlanarF(&src, &dst, kvImageNoFlags) == kvImageNoError;
	} else if (fmt == kCVPixelFormatType_OneComponent32Float) {
		for (uint32_t y = 0; y < h; y++)
			memcpy(out + (size_t)y * w, base + (size_t)y * stride, w * sizeof(float));
	} else if (fmt == kCVPixelFormatType_OneComponent8) {
		for (uint32_t y = 0; y < h; y++)
			for (uint32_t x = 0; x < w; x++)
				out[(size_t)y * w + x] = (float)base[(size_t)y * stride + x] / 255.0f;
	} else {
		ok = false;
	}

	CVPixelBufferUnlockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
	return ok;
}

bool pb_matte_model_run(struct pb_matte_model *m, const uint8_t *bgra, uint32_t linesize, float *out)
{
	@autoreleasepool {
		if (CVPixelBufferLockBaseAddress(m->input, 0) != kCVReturnSuccess)
			return false;
		uint8_t *dst = CVPixelBufferGetBaseAddress(m->input);
		const size_t dst_stride = CVPixelBufferGetBytesPerRow(m->input);
		for (uint32_t y = 0; y < m->height; y++)
			memcpy(dst + (size_t)y * dst_stride, bgra + (size_t)y * linesize, (size_t)m->width * 4);
		CVPixelBufferUnlockBaseAddress(m->input, 0);

		return matte_run(m, out);
	}
}
