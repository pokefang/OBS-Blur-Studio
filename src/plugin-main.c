/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#include <obs-module.h>

#include "live-state.h"
#ifdef __APPLE__
#include "depth-share.h"
#endif

#ifndef PLUGIN_VERSION
#define PLUGIN_VERSION "0.0.0"
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-power-blur", "en-US")

extern struct obs_source_info power_blur_filter;
#ifdef __APPLE__
extern struct obs_source_info depth_blur_filter;
extern struct obs_source_info depth_key_filter;
extern struct obs_source_info person_key_filter;
#endif

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("PowerBlur");
}

bool obs_module_load(void)
{
	obs_register_source(&power_blur_filter);
#ifdef __APPLE__
	/* The depth filters and the Person Key run their model through Core
	 * ML, so they are macOS only. */
	obs_register_source(&depth_blur_filter);
	obs_register_source(&depth_key_filter);
	obs_register_source(&person_key_filter);
#endif
	pb_live_state_init();
	blog(LOG_INFO, "[power-blur] loaded version %s", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
#ifdef __APPLE__
	/* Models let go of without waiting may still be stopping. */
	pb_depth_share_shutdown();
#endif
	pb_live_state_free();
}
