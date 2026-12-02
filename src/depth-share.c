/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#include "depth-share.h"

#include <obs-module.h>
#include <util/bmem.h>
#include <util/threading.h>

#include <sys/sysctl.h>

struct entry {
	struct entry *next;
	const void *key;
	enum pb_depth_model_id model;
	enum pb_compute_units units;
	struct pb_depth_worker *worker;
	int users;
};

struct pb_depth_share {
	struct entry *entry;
	int consumer;
};

static pthread_mutex_t hub_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct entry *hub;

static const char *model_file(enum pb_depth_model_id model)
{
	switch (model) {
	case PB_MODEL_VDA_SMALL:
		return "models/VideoDepthAnythingSmallF16.mlmodelc";
	case PB_MODEL_PERSON:
		return "models/RobustVideoMattingMNV3F16.mlmodelc";
	case PB_MODEL_DA2_SMALL:
	default:
		return "models/DepthAnythingV2SmallF16.mlmodelc";
	}
}

bool pb_depth_model_installed(enum pb_depth_model_id model)
{
	char *path = obs_module_file(model_file(model));
	const bool found = path != NULL;
	bfree(path);
	return found;
}

static bool has_neural_engine(void)
{
	int arm = 0;
	size_t size = sizeof(arm);
	return sysctlbyname("hw.optional.arm64", &arm, &size, NULL, 0) == 0 && arm;
}

enum pb_compute_units pb_depth_model_units(enum pb_depth_model_id model, enum pb_compute_units wanted)
{
	switch (model) {
	case PB_MODEL_VDA_SMALL:
		return PB_COMPUTE_GPU;
	case PB_MODEL_PERSON:
		return has_neural_engine() ? PB_COMPUTE_NEURAL_ENGINE : PB_COMPUTE_ALL;
	case PB_MODEL_DA2_SMALL:
	default:
		return wanted;
	}
}

struct pb_depth_share *pb_depth_share_acquire(const void *key, enum pb_depth_model_id model,
					      enum pb_compute_units units)
{
	pthread_mutex_lock(&hub_mutex);
	struct entry *e = hub;
	while (e && !(e->key == key && e->model == model && e->units == units))
		e = e->next;
	if (!e) {
		/* Starting a worker only spawns its thread; loading happens
		 * there. */
		char *path = obs_module_file(model_file(model));
		e = bzalloc(sizeof(*e));
		e->key = key;
		e->model = model;
		e->units = units;
		e->worker = pb_depth_worker_create(path, units);
		bfree(path);
		e->next = hub;
		hub = e;
	}
	e->users++;
	struct pb_depth_share *s = bzalloc(sizeof(*s));
	s->entry = e;
	s->consumer = pb_depth_worker_add_consumer(e->worker);
	if (e->users > 1)
		blog(LOG_INFO, "[depth] %d depth filters share one depth model on a source", e->users);
	pthread_mutex_unlock(&hub_mutex);
	return s;
}

static void *wind_down(void *param)
{
	os_set_thread_name("power-blur: depth wind down");
	pb_depth_worker_destroy(param);
	return NULL;
}

void pb_depth_share_release(struct pb_depth_share *s, bool wait)
{
	if (!s)
		return;

	struct pb_depth_worker *stop = NULL;
	pthread_mutex_lock(&hub_mutex);
	struct entry *e = s->entry;
	pb_depth_worker_remove_consumer(e->worker, s->consumer);
	if (--e->users == 0) {
		struct entry **pp = &hub;
		while (*pp && *pp != e)
			pp = &(*pp)->next;
		if (*pp)
			*pp = e->next;
		stop = e->worker;
		bfree(e);
	}
	pthread_mutex_unlock(&hub_mutex);
	bfree(s);

	if (stop && wait) {
		pb_depth_worker_destroy(stop);
	} else if (stop) {
		pthread_t thread;
		if (pthread_create(&thread, NULL, wind_down, stop) == 0)
			pthread_detach(thread);
		else
			pb_depth_worker_destroy(stop);
	}
}

struct pb_depth_worker *pb_depth_share_worker(const struct pb_depth_share *s)
{
	return s->entry->worker;
}

int pb_depth_share_consumer(const struct pb_depth_share *s)
{
	return s->consumer;
}

int pb_depth_share_users(const struct pb_depth_share *s)
{
	pthread_mutex_lock(&hub_mutex);
	const int users = s->entry->users;
	pthread_mutex_unlock(&hub_mutex);
	return users;
}
