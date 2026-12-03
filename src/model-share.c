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

#include "model-share.h"

#include <obs-module.h>
#include <util/bmem.h>
#include <util/threading.h>

#include <sys/sysctl.h>

struct entry {
	struct entry *next;
	const void *key;
	enum pb_model_id model;
	enum pb_compute_units units;
	struct pb_model_worker *worker;
	int users;
};

struct pb_model_share {
	struct entry *entry;
	int consumer;
};

static pthread_mutex_t hub_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct entry *hub;

static const char *model_file(enum pb_model_id model)
{
	UNUSED_PARAMETER(model);
	return "models/RobustVideoMattingMNV3F16.mlmodelc";
}

bool pb_model_installed(enum pb_model_id model)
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

enum pb_compute_units pb_model_units(enum pb_model_id model, enum pb_compute_units wanted)
{
	UNUSED_PARAMETER(model);
	UNUSED_PARAMETER(wanted);
	return has_neural_engine() ? PB_COMPUTE_NEURAL_ENGINE : PB_COMPUTE_ALL;
}

struct pb_model_share *pb_model_share_acquire(const void *key, enum pb_model_id model,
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
		e->worker = pb_model_worker_create(path, units);
		bfree(path);
		e->next = hub;
		hub = e;
	}
	e->users++;
	struct pb_model_share *s = bzalloc(sizeof(*s));
	s->entry = e;
	s->consumer = pb_model_worker_add_consumer(e->worker);
	if (e->users > 1)
		blog(LOG_INFO, "[fang-effects] %d filters share one model on a source", e->users);
	pthread_mutex_unlock(&hub_mutex);
	return s;
}

/* Workers stopped without waiting, each on a thread of its own. They are
 * joined once done, and all of them when the module unloads, so no plugin
 * code runs after OBS lets go of the module. */
struct wind_down {
	struct wind_down *next;
	pthread_t thread;
	struct pb_model_worker *worker;
	volatile long done;
};

static pthread_mutex_t wind_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct wind_down *winding;

static void *wind_down(void *param)
{
	struct wind_down *wd = param;
	os_set_thread_name("fang-effects: model wind down");
	pb_model_worker_destroy(wd->worker);
	os_atomic_set_long(&wd->done, 1);
	return NULL;
}

/* Joins the wind down threads that are done, or all of them. */
static void join_wind_downs(bool all)
{
	pthread_mutex_lock(&wind_mutex);
	struct wind_down **pp = &winding;
	while (*pp) {
		struct wind_down *wd = *pp;
		if (all || os_atomic_load_long(&wd->done)) {
			pthread_join(wd->thread, NULL);
			*pp = wd->next;
			bfree(wd);
		} else {
			pp = &wd->next;
		}
	}
	pthread_mutex_unlock(&wind_mutex);
}

void pb_model_share_shutdown(void)
{
	join_wind_downs(true);
}

void pb_model_share_release(struct pb_model_share *s, bool wait)
{
	if (!s)
		return;

	struct pb_model_worker *stop = NULL;
	pthread_mutex_lock(&hub_mutex);
	struct entry *e = s->entry;
	pb_model_worker_remove_consumer(e->worker, s->consumer);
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
		pb_model_worker_destroy(stop);
	} else if (stop) {
		join_wind_downs(false);
		struct wind_down *wd = bzalloc(sizeof(*wd));
		wd->worker = stop;
		pthread_mutex_lock(&wind_mutex);
		if (pthread_create(&wd->thread, NULL, wind_down, wd) == 0) {
			wd->next = winding;
			winding = wd;
			wd = NULL;
		}
		pthread_mutex_unlock(&wind_mutex);
		if (wd) {
			pb_model_worker_destroy(stop);
			bfree(wd);
		}
	}
}

struct pb_model_worker *pb_model_share_worker(const struct pb_model_share *s)
{
	return s->entry->worker;
}

int pb_model_share_consumer(const struct pb_model_share *s)
{
	return s->consumer;
}

int pb_model_share_users(const struct pb_model_share *s)
{
	pthread_mutex_lock(&hub_mutex);
	const int users = s->entry->users;
	pthread_mutex_unlock(&hub_mutex);
	return users;
}
