/*
 * Power Blur for OBS Studio
 * Copyright (C) 2026 Design Buff LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#pragma once

#include <stdbool.h>

/*
 * Tracks whether OBS is sending its output anywhere: streaming, recording
 * (paused counts), replay buffer or virtual camera. Updated from frontend
 * events on the UI thread, read lock free from the render thread.
 */

void pb_live_state_init(void);
void pb_live_state_free(void);
bool pb_live_state_active(void);
