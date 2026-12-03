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

#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <Vision/Vision.h>

#include <string.h>

#include "person-track.h"

#if !__has_feature(objc_arc)
#error "person-track.m needs ARC (-fobjc-arc)"
#endif

/* Joints below this confidence are left out. */
#define MIN_JOINT_CONFIDENCE 0.3f
/* Boxes and faces below this confidence are left out. */
#define MIN_BOX_CONFIDENCE 0.3f

struct pb_tracker {
	void *handler; /* VNSequenceRequestHandler */
	void *body;    /* VNDetectHumanRectanglesRequest, upper body */
	void *face;    /* VNDetectFaceRectanglesRequest */
	void *pose;    /* VNDetectHumanBodyPoseRequest */
	CVPixelBufferRef frame;
	uint32_t width, height;
};

struct pb_tracker *pb_tracker_create(void)
{
	@autoreleasepool {
		struct pb_tracker *t = calloc(1, sizeof(*t));
		if (!t)
			return NULL;
		t->handler = (void *)CFBridgingRetain([[VNSequenceRequestHandler alloc] init]);
		VNDetectHumanRectanglesRequest *body = [[VNDetectHumanRectanglesRequest alloc] init];
		if (@available(macOS 12.0, *))
			body.upperBodyOnly = YES;
		t->body = (void *)CFBridgingRetain(body);
		t->face = (void *)CFBridgingRetain([[VNDetectFaceRectanglesRequest alloc] init]);
		t->pose = (void *)CFBridgingRetain([[VNDetectHumanBodyPoseRequest alloc] init]);
		return t;
	}
}

void pb_tracker_destroy(struct pb_tracker *t)
{
	if (!t)
		return;
	@autoreleasepool {
		if (t->handler)
			CFBridgingRelease(t->handler);
		if (t->body)
			CFBridgingRelease(t->body);
		if (t->face)
			CFBridgingRelease(t->face);
		if (t->pose)
			CFBridgingRelease(t->pose);
	}
	if (t->frame)
		CVPixelBufferRelease(t->frame);
	free(t);
}

/* Vision boxes are normalized with the origin at the bottom left. */
static struct pb_track_box to_box(CGRect r)
{
	struct pb_track_box b = {
		.x0 = (float)r.origin.x,
		.x1 = (float)(r.origin.x + r.size.width),
		.y0 = (float)(1.0 - (r.origin.y + r.size.height)),
		.y1 = (float)(1.0 - r.origin.y),
	};
	return b;
}

static void add_joint(struct pb_track_pose *p, NSDictionary<VNHumanBodyPoseObservationJointName, VNRecognizedPoint *> *pts,
		      VNHumanBodyPoseObservationJointName name, enum pb_joint joint)
{
	VNRecognizedPoint *pt = pts[name];
	if (!pt || pt.confidence < MIN_JOINT_CONFIDENCE || p->count >= PB_TRACK_MAX_JOINTS)
		return;
	p->x[p->count] = (float)pt.location.x;
	p->y[p->count] = (float)(1.0 - pt.location.y);
	p->joint[p->count] = joint;
	p->count++;
}

bool pb_tracker_run(struct pb_tracker *t, const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t linesize,
		    struct pb_track_result *out)
{
	memset(out, 0, sizeof(*out));
	@autoreleasepool {
		if (!t->frame || t->width != width || t->height != height) {
			if (t->frame)
				CVPixelBufferRelease(t->frame);
			t->frame = NULL;
			NSDictionary *attrs = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}};
			if (CVPixelBufferCreate(kCFAllocatorDefault, width, height, kCVPixelFormatType_32BGRA,
						(__bridge CFDictionaryRef)attrs, &t->frame) != kCVReturnSuccess)
				return false;
			t->width = width;
			t->height = height;
		}
		if (CVPixelBufferLockBaseAddress(t->frame, 0) != kCVReturnSuccess)
			return false;
		uint8_t *dst = CVPixelBufferGetBaseAddress(t->frame);
		const size_t stride = CVPixelBufferGetBytesPerRow(t->frame);
		for (uint32_t y = 0; y < height; y++)
			memcpy(dst + (size_t)y * stride, bgra + (size_t)y * linesize, (size_t)width * 4);
		CVPixelBufferUnlockBaseAddress(t->frame, 0);

		VNSequenceRequestHandler *handler = (__bridge VNSequenceRequestHandler *)t->handler;
		VNDetectHumanRectanglesRequest *body = (__bridge VNDetectHumanRectanglesRequest *)t->body;
		VNDetectFaceRectanglesRequest *face = (__bridge VNDetectFaceRectanglesRequest *)t->face;
		VNDetectHumanBodyPoseRequest *pose = (__bridge VNDetectHumanBodyPoseRequest *)t->pose;
		NSError *error = nil;
		if (![handler performRequests:@[body, face, pose] onCVPixelBuffer:t->frame error:&error])
			return false;

		for (VNHumanObservation *o in body.results) {
			if (out->bodies >= PB_TRACK_MAX)
				break;
			if (o.confidence >= MIN_BOX_CONFIDENCE)
				out->body[out->bodies++] = to_box(o.boundingBox);
		}
		for (VNFaceObservation *o in face.results) {
			if (out->faces >= PB_TRACK_MAX)
				break;
			if (o.confidence >= MIN_BOX_CONFIDENCE)
				out->face[out->faces++] = to_box(o.boundingBox);
		}
		for (VNHumanBodyPoseObservation *o in pose.results) {
			if (out->poses >= PB_TRACK_MAX)
				break;
			NSDictionary<VNHumanBodyPoseObservationJointName, VNRecognizedPoint *> *pts =
				[o recognizedPointsForJointsGroupName:VNHumanBodyPoseObservationJointsGroupNameAll
								error:&error];
			if (!pts)
				continue;
			struct pb_track_pose *p = &out->pose[out->poses];
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameNose, PB_JOINT_NOSE);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameNeck, PB_JOINT_NECK);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameLeftShoulder, PB_JOINT_L_SHOULDER);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameRightShoulder, PB_JOINT_R_SHOULDER);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameLeftElbow, PB_JOINT_L_ELBOW);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameRightElbow, PB_JOINT_R_ELBOW);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameLeftWrist, PB_JOINT_L_WRIST);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameRightWrist, PB_JOINT_R_WRIST);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameLeftHip, PB_JOINT_L_HIP);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameRightHip, PB_JOINT_R_HIP);
			add_joint(p, pts, VNHumanBodyPoseObservationJointNameRoot, PB_JOINT_ROOT);
			if (p->count)
				out->poses++;
		}
		return true;
	}
}
