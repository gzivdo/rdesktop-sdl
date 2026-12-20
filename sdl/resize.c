/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <time.h>
#include "rdesktop.h"
#include "ui.h"

extern RD_BOOL g_pending_resize_defer;
extern uint32 g_requested_session_width, g_requested_session_height;
extern time_t g_wait_for_deactivate_ts;

/* Keep resize state separate from g_pending_resize: the legacy main loop
 * interprets that flag as permission to disconnect and log in again. */
static Uint64 due, sent;
static bool waiting;

void sdl_size_changed(Uint64 now)
{
	due = g_view_width ? 0 : now + 200;
	sdl_expose();
}

void sdl_size_received(void)
{
	waiting = false;
}

void sdl_resize_tick(Uint64 now)
{
	if (!due || now < due || g_pending_resize_defer || !rdpedisp_is_available())
		return;
	if (waiting && now - sent < 5000)
		return;
	int pw, ph;
	if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) ||
	    !SDL_GetRenderOutputSize(renderer, &pw, &ph) || pw < 200 || ph < 200)
		return;
	due = 0;
	uint32 width = pw, height = ph;
	utils_apply_session_size_limitations(&width, &height);
	if (width == (uint32) desktop->w && height == (uint32) desktop->h)
		return;
	g_requested_session_width = width;
	g_requested_session_height = height;
	logger(GUI, Verbose, "Requesting %ux%u via RDPEDISP", width, height);
	waiting = true;
	sent = now;
	g_wait_for_deactivate_ts = time(NULL);
	rdpedisp_set_session_size(width, height);
}
