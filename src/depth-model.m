/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#import <Accelerate/Accelerate.h>
#import <CoreML/CoreML.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <stdio.h>
#include <string.h>

#include "depth-model.h"

#if !__has_feature(objc_arc)
#error "depth-model.m needs ARC (-fobjc-arc)"
#endif

struct pb_depth_model {
	void *model; /* MLModel, retained through CFBridgingRetain */
	void *input_name;
	void *output_name;
	CVPixelBufferRef input;
	uint32_t width;
	uint32_t height;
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

struct pb_depth_model *pb_depth_model_create(const char *path, enum pb_compute_units units, char *err,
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

		/* One image in, one image out. */
		MLFeatureDescription *in = nil, *out = nil;
		for (MLFeatureDescription *d in model.modelDescription.inputDescriptionsByName.allValues)
			if (d.type == MLFeatureTypeImage)
				in = d;
		for (MLFeatureDescription *d in model.modelDescription.outputDescriptionsByName.allValues)
			if (d.type == MLFeatureTypeImage)
				out = d;
		if (!in || !out) {
			set_err(err, err_size, @"the model does not take and return an image");
			return NULL;
		}

		MLImageConstraint *ic = in.imageConstraint;
		struct pb_depth_model *m = calloc(1, sizeof(*m));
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
		return m;
	}
}

void pb_depth_model_destroy(struct pb_depth_model *m)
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
	}
	free(m);
}

void pb_depth_model_size(const struct pb_depth_model *m, uint32_t *width, uint32_t *height)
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

bool pb_depth_model_run(struct pb_depth_model *m, const uint8_t *bgra, uint32_t linesize, float *out)
{
	@autoreleasepool {
		if (CVPixelBufferLockBaseAddress(m->input, 0) != kCVReturnSuccess)
			return false;
		uint8_t *dst = CVPixelBufferGetBaseAddress(m->input);
		const size_t dst_stride = CVPixelBufferGetBytesPerRow(m->input);
		for (uint32_t y = 0; y < m->height; y++)
			memcpy(dst + (size_t)y * dst_stride, bgra + (size_t)y * linesize, (size_t)m->width * 4);
		CVPixelBufferUnlockBaseAddress(m->input, 0);

		MLModel *model = (__bridge MLModel *)m->model;
		NSString *in_name = (__bridge NSString *)m->input_name;
		NSString *out_name = (__bridge NSString *)m->output_name;

		NSError *error = nil;
		MLDictionaryFeatureProvider *features = [[MLDictionaryFeatureProvider alloc]
			initWithDictionary:@{in_name: [MLFeatureValue featureValueWithPixelBuffer:m->input]}
				     error:&error];
		if (!features)
			return false;

		id<MLFeatureProvider> result = [model predictionFromFeatures:features error:&error];
		if (!result)
			return false;

		CVPixelBufferRef depth = [result featureValueForName:out_name].imageBufferValue;
		return depth && read_output(depth, m->width, m->height, out);
	}
}
