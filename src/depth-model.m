/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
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

/* Video Depth Anything streaming step: besides the image, the model takes
 * NUM_CACHES temporal caches c0..c7, each [rows, CACHE_LEN, cols], and
 * returns this frame's hidden states h0..h7, each [rows, 1, cols]. The host
 * keeps the history and builds the caches from it the way the reference
 * video_depth_stream.py does: the first frame is kept as an anchor, plus a
 * slowly moving older frame and the newest frames. */
#define NUM_CACHES 8
#define CACHE_LEN 31
#define INFER_LEN 32
#define GAP 41
/* The history peaks at GAP + 2 frames, just before the oldest moving one
 * is dropped. */
#define MAX_HISTORY (GAP + 2)

/* RobustVideoMatting: besides the image "src", the model takes four
 * recurrent states r1i..r4i and returns alpha "pha" and the next states
 * r1o..r4o. Zero states start a new sequence. */
#define NUM_STATES 4

struct cache {
	void *array; /* MLMultiArray over `data`, fp16, contiguous */
	uint16_t *data;
	size_t rows, cols;
	size_t offset; /* into a history block */
};

struct pb_depth_model {
	void *model; /* MLModel, retained through CFBridgingRetain */
	void *input_name;
	void *output_name;
	CVPixelBufferRef input;
	uint32_t width;
	uint32_t height;

	/* Streaming models only. */
	bool streaming;
	struct cache caches[NUM_CACHES];
	size_t block_size; /* fp16 values of one frame's hidden states */
	uint16_t *history[MAX_HISTORY];
	int history_len;
	uint16_t *spare[MAX_HISTORY + 1]; /* freed blocks, reused */
	int spare_len;
	uint64_t frames;

	/* Recurrent matte models only: MLFeatureValues, retained. `state` is
	 * what goes in on the next frame, `zero` the start of a sequence. */
	bool matte;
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

/* ------------------------------------------------------------------------- */
/* Streaming caches                                                           */

static bool setup_caches(struct pb_depth_model *m, MLModelDescription *desc)
{
	if (@available(macOS 14.0, *)) {
		size_t offset = 0;
		for (int i = 0; i < NUM_CACHES; i++) {
			NSString *cname = [NSString stringWithFormat:@"c%d", i];
			NSString *hname = [NSString stringWithFormat:@"h%d", i];
			MLFeatureDescription *d = desc.inputDescriptionsByName[cname];
			if (!d || d.type != MLFeatureTypeMultiArray || !desc.outputDescriptionsByName[hname])
				return false;
			MLMultiArrayConstraint *mc = d.multiArrayConstraint;
			NSArray<NSNumber *> *shape = mc.shape;
			if (mc.dataType != MLMultiArrayDataTypeFloat16 || shape.count != 3 ||
			    shape[1].unsignedLongValue != CACHE_LEN)
				return false;

			struct cache *c = &m->caches[i];
			c->rows = shape[0].unsignedLongValue;
			c->cols = shape[2].unsignedLongValue;
			c->offset = offset;
			offset += c->rows * c->cols;
			c->data = calloc(c->rows * CACHE_LEN * c->cols, sizeof(uint16_t));
			if (!c->data)
				return false;

			NSError *error = nil;
			MLMultiArray *a = [[MLMultiArray alloc] initWithDataPointer:c->data
									      shape:shape
									   dataType:MLMultiArrayDataTypeFloat16
									    strides:@[@(CACHE_LEN * c->cols), @(c->cols), @1]
								        deallocator:nil
									      error:&error];
			if (!a)
				return false;
			c->array = (void *)CFBridgingRetain(a);
		}
		m->block_size = offset;
		m->streaming = true;
		return true;
	}
	return false;
}

static uint16_t *take_block(struct pb_depth_model *m)
{
	if (m->spare_len)
		return m->spare[--m->spare_len];
	return malloc(m->block_size * sizeof(uint16_t));
}

static void release_block(struct pb_depth_model *m, uint16_t *block)
{
	if (m->spare_len < (int)(sizeof(m->spare) / sizeof(m->spare[0])))
		m->spare[m->spare_len++] = block;
	else
		free(block);
}

/* Cache k (of CACHE_LEN) of every input comes from blocks[k]. */
static void fill_caches(struct pb_depth_model *m, uint16_t *const *blocks)
{
	for (int i = 0; i < NUM_CACHES; i++) {
		const struct cache *c = &m->caches[i];
		const size_t row_bytes = c->cols * sizeof(uint16_t);
		for (size_t r = 0; r < c->rows; r++) {
			uint16_t *dst = c->data + r * CACHE_LEN * c->cols;
			for (int k = 0; k < CACHE_LEN; k++)
				memcpy(dst + (size_t)k * c->cols, blocks[k] + c->offset + r * c->cols, row_bytes);
		}
	}
}

/* Copies a [rows, ..., cols] fp16 or fp32 multiarray, whose last axis is
 * contiguous and whose rows are `row_axis` apart, into `dst` as fp16 (when
 * `half`) or fp32. */
static bool copy_array(MLMultiArray *a, size_t rows, size_t cols, NSUInteger row_axis, void *dst, bool half)
{
	if (@available(macOS 12.3, *)) {
		NSArray<NSNumber *> *strides = a.strides;
		if ((size_t)a.count != rows * cols || strides.lastObject.integerValue != 1)
			return false;
		const size_t row_stride = (size_t)strides[row_axis].integerValue;
		const MLMultiArrayDataType type = a.dataType;
		if (type != MLMultiArrayDataTypeFloat16 && type != MLMultiArrayDataTypeFloat32)
			return false;
		const size_t in_size = type == MLMultiArrayDataTypeFloat16 ? 2 : 4;
		const size_t out_size = half ? 2 : 4;

		__block bool ok = true;
		[a getBytesWithHandler:^(const void *bytes, NSInteger size) {
			(void)size;
			vImage_Buffer src = {(void *)bytes, rows, cols, row_stride * in_size};
			vImage_Buffer out = {dst, rows, cols, cols * out_size};
			vImage_Error e;
			if (in_size == out_size) {
				for (size_t r = 0; r < rows; r++)
					memcpy((uint8_t *)dst + r * cols * out_size,
					       (const uint8_t *)bytes + r * row_stride * in_size, cols * out_size);
				e = kvImageNoError;
			} else if (half) {
				e = vImageConvert_PlanarFtoPlanar16F(&src, &out, kvImageNoFlags);
			} else {
				e = vImageConvert_Planar16FtoPlanarF(&src, &out, kvImageNoFlags);
			}
			ok = e == kvImageNoError;
		}];
		return ok;
	}
	return false;
}

/* One streaming step on the image in m->input and the caches as filled.
 * Stores this frame's hidden states in `block` and, if `depth` is not NULL,
 * the depth map. */
static bool stream_step(struct pb_depth_model *m, uint16_t *block, float *depth)
{
	MLModel *model = (__bridge MLModel *)m->model;
	NSString *in_name = (__bridge NSString *)m->input_name;
	NSString *out_name = (__bridge NSString *)m->output_name;

	NSMutableDictionary *feed = [NSMutableDictionary dictionaryWithCapacity:NUM_CACHES + 1];
	feed[in_name] = [MLFeatureValue featureValueWithPixelBuffer:m->input];
	for (int i = 0; i < NUM_CACHES; i++)
		feed[[NSString stringWithFormat:@"c%d", i]] =
			[MLFeatureValue featureValueWithMultiArray:(__bridge MLMultiArray *)m->caches[i].array];

	NSError *error = nil;
	MLDictionaryFeatureProvider *features = [[MLDictionaryFeatureProvider alloc] initWithDictionary:feed
												  error:&error];
	if (!features)
		return false;
	id<MLFeatureProvider> result = [model predictionFromFeatures:features error:&error];
	if (!result)
		return false;

	for (int i = 0; i < NUM_CACHES; i++) {
		const struct cache *c = &m->caches[i];
		MLMultiArray *h = [result featureValueForName:[NSString stringWithFormat:@"h%d", i]].multiArrayValue;
		if (!h || !copy_array(h, c->rows, c->cols, 0, block + c->offset, true))
			return false;
	}
	if (!depth)
		return true;
	MLMultiArray *d = [result featureValueForName:out_name].multiArrayValue;
	return d && d.shape.count == 4 && copy_array(d, m->height, m->width, 2, depth, false);
}

/* Follows video_depth_stream.py: the first frame warms the caches with its
 * own hidden states, then each frame sees the first frame, one older frame
 * that moves along GAP frames behind, and the newest frames. */
static bool stream_run(struct pb_depth_model *m, float *out)
{
	uint16_t *cur[CACHE_LEN];

	if (m->history_len == 0) {
		uint16_t *first = take_block(m);
		if (!first)
			return false;
		for (int i = 0; i < NUM_CACHES; i++)
			memset(m->caches[i].data, 0, m->caches[i].rows * CACHE_LEN * m->caches[i].cols * 2);
		bool ok = stream_step(m, first, NULL);
		if (ok) {
			for (int k = 0; k < CACHE_LEN; k++)
				cur[k] = first;
			fill_caches(m, cur);
		}
		uint16_t *warm = ok ? take_block(m) : NULL;
		ok = warm && stream_step(m, warm, out);
		release_block(m, first);
		if (!ok) {
			if (warm)
				release_block(m, warm);
			return false;
		}
		m->history[m->history_len++] = warm;
		for (int k = 1; k < INFER_LEN; k++) {
			uint16_t *copy = take_block(m);
			if (!copy) {
				pb_depth_model_reset(m);
				return false;
			}
			memcpy(copy, warm, m->block_size * sizeof(uint16_t));
			m->history[m->history_len++] = copy;
		}
		m->frames = 1;
		return true;
	}

	const int n = m->history_len;
	cur[0] = m->history[0];
	cur[1] = m->history[1];
	for (int k = 2; k < CACHE_LEN; k++)
		cur[k] = m->history[n - (CACHE_LEN - k)];
	fill_caches(m, cur);

	uint16_t *block = take_block(m);
	if (!block)
		return false;
	if (!stream_step(m, block, out)) {
		release_block(m, block);
		return false;
	}
	m->history[m->history_len++] = block;
	if (m->frames + INFER_LEN > GAP + 1) {
		release_block(m, m->history[1]);
		memmove(&m->history[1], &m->history[2], (size_t)(m->history_len - 2) * sizeof(m->history[0]));
		m->history_len--;
	}
	m->frames++;
	return true;
}

static bool read_output(CVPixelBufferRef buf, uint32_t w, uint32_t h, float *out);

/* ------------------------------------------------------------------------- */
/* Recurrent matte                                                            */

static void set_state(struct pb_depth_model *m, int i, MLFeatureValue *v)
{
	if (m->state[i])
		CFBridgingRelease(m->state[i]);
	m->state[i] = (void *)CFBridgingRetain(v);
}

static bool setup_states(struct pb_depth_model *m, MLModelDescription *desc)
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
	m->matte = true;
	return true;
}

/* One matte step on the image in m->input. Keeps the new states for the
 * next frame. */
static bool matte_run(struct pb_depth_model *m, float *out)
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

		/* One image in, and depth out as an image or, for a streaming
		 * model, as a multiarray named "depth"; or for a recurrent matte
		 * model, alpha out as the image "pha". */
		MLModelDescription *desc = model.modelDescription;
		MLFeatureDescription *in = nil, *out = nil;
		for (MLFeatureDescription *d in desc.inputDescriptionsByName.allValues)
			if (d.type == MLFeatureTypeImage)
				in = d;
		for (MLFeatureDescription *d in desc.outputDescriptionsByName.allValues)
			if (d.type == MLFeatureTypeImage)
				out = d;
		const bool streaming = desc.inputDescriptionsByName[@"c0"] != nil;
		const bool matte = desc.inputDescriptionsByName[@"r1i"] != nil;
		if (streaming)
			out = desc.outputDescriptionsByName[@"depth"];
		if (matte)
			out = desc.outputDescriptionsByName[@"pha"];
		if (!in || !out) {
			set_err(err, err_size, @"the model does not take an image and return depth or a matte");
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

		if (streaming && !setup_caches(m, desc)) {
			pb_depth_model_destroy(m);
			set_err(err, err_size, @"the streaming model's caches are not [rows, 31, cols] fp16");
			return NULL;
		}
		if (matte && !setup_states(m, desc)) {
			pb_depth_model_destroy(m);
			set_err(err, err_size, @"the matte model does not have recurrent states r1i..r4i and r1o..r4o");
			return NULL;
		}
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
		for (int i = 0; i < NUM_CACHES; i++)
			if (m->caches[i].array)
				CFBridgingRelease(m->caches[i].array);
		for (int i = 0; i < NUM_STATES; i++) {
			if (m->state[i])
				CFBridgingRelease(m->state[i]);
			if (m->zero[i])
				CFBridgingRelease(m->zero[i]);
		}
	}
	for (int i = 0; i < NUM_CACHES; i++)
		free(m->caches[i].data);
	for (int i = 0; i < m->history_len; i++)
		free(m->history[i]);
	for (int i = 0; i < m->spare_len; i++)
		free(m->spare[i]);
	free(m);
}

void pb_depth_model_reset(struct pb_depth_model *m)
{
	if (m->matte) {
		@autoreleasepool {
			for (int i = 0; i < NUM_STATES; i++)
				set_state(m, i, (__bridge MLFeatureValue *)m->zero[i]);
		}
	}
	for (int i = 0; i < m->history_len; i++)
		release_block(m, m->history[i]);
	m->history_len = 0;
	m->frames = 0;
}

bool pb_depth_model_is_streaming(const struct pb_depth_model *m)
{
	return m->streaming || m->matte;
}

enum pb_model_output pb_depth_model_output(const struct pb_depth_model *m)
{
	return m->matte ? PB_OUTPUT_MATTE : PB_OUTPUT_DEPTH;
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

		if (m->streaming)
			return stream_run(m, out);
		if (m->matte)
			return matte_run(m, out);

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
