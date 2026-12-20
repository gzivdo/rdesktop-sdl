/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>
#include "rdesktop.h"
#include "ui.h"

extern int g_dpi;
extern RD_BOOL g_hide_decorations;
extern char g_title[], g_keymapname[];
extern unsigned int g_keylayout;
extern RD_BOOL g_desktop_save, g_polygon_ellipse_orders;
RD_BOOL g_dynamic_session_resize = False;
time_t g_wait_for_deactivate_ts;
SDL_Window *window;
SDL_Renderer *renderer;

void sdl_fail(const char *operation)
{
	logger(GUI, Error, "SDL %s failed: %s", operation, SDL_GetError());
	exit(EX_OSERR);
}

RD_BOOL ui_init(void)
{
	/* Leave idle blanking and sleep to the desktop, even during RDP updates. */
	SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
	if (!SDL_Init(SDL_INIT_VIDEO))
		sdl_fail("video initialization");
	if (!g_dpi)
		g_dpi = 96;
	if (g_server_depth == -1)
		g_server_depth = 24;
	g_desktop_save = g_polygon_ellipse_orders = False;
	FILE *file = xkeymap_open(g_keymapname);
	if (file)
	{
		char line[128];
		while (fgets(line, sizeof(line), file))
			if (sscanf(line, "map %x", &g_keylayout) == 1)
				break;
		fclose(file);
	}
	if (g_rdpclip && !cliprdr_init())
		return False;
	return True;
}

static float density(void)
{
	const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
	return mode && mode->pixel_density > 0 ? mode->pixel_density : 1;
}

void ui_get_screen_size(uint32 *w, uint32 *h)
{
	const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
	if (!mode)
		sdl_fail("get display size");
	*w = mode->w * density() + 0.5f;
	*h = mode->h * density() + 0.5f;
}

void ui_get_screen_size_from_percentage(uint32 pw, uint32 ph, uint32 *w, uint32 *h)
{
	ui_get_screen_size(w, h);
	*w = *w * pw / 100;
	*h = *h * ph / 100;
}

void ui_get_workarea_size(uint32 *w, uint32 *h)
{
	SDL_Rect area;
	if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area))
		return ui_get_screen_size(w, h);
	*w = area.w * density() + 0.5f;
	*h = area.h * density() + 0.5f;
}

RD_BOOL ui_create_window(uint32 width, uint32 height)
{
	float scale = density();
	int w = SDL_ceilf((g_view_width ? (uint32)g_view_width : width) / scale);
	int h = SDL_ceilf((g_view_height ? (uint32)g_view_height : height) / scale);
	window = SDL_CreateWindow(g_title, w, h,
				 SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE |
				 (g_hide_decorations ? SDL_WINDOW_BORDERLESS : 0) |
				 (g_fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
	if (!window)
		sdl_fail("create window");
	renderer = SDL_CreateRenderer(window, NULL);
	if (!renderer)
		sdl_fail("create renderer");
	SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
	ui_resize_window(width, height);
	logger(GUI, Notice, "SDL video=%s renderer=%s", SDL_GetCurrentVideoDriver(),
	       SDL_GetRendererName(renderer));
	sdl_present();
	sdl_keyboard_grab(true);
	sdl_size_changed(SDL_GetTicks());
	return True;
}

RD_BOOL ui_have_window(void) { return window != NULL; }
void ui_seamless_end(void) {}
void ui_bell(void) { SDL_FlashWindow(window, SDL_FLASH_BRIEFLY); }

void ui_destroy_window(void)
{
	sdl_input_reset();
	sdl_clip_reset();
	sdl_destroy_frame();
	if (renderer)
		SDL_DestroyRenderer(renderer);
	if (window)
		SDL_DestroyWindow(window);
	renderer = NULL;
	window = NULL;
}

void ui_deinit(void) { SDL_Quit(); }

void ui_pump_events(void)
{
	if (sdl_stats)
	{
		static Uint64 previous;
		Uint64 now = SDL_GetTicksNS();
		if (previous)
			sdl_max_pump_ns = MAX(sdl_max_pump_ns, now - previous);
		previous = now;
	}
	SDL_Event event;
	for (int n = 0; n < 128; n++)
	{
		if (!SDL_PollEvent(&event))
		{
			sdl_input_idle();
			break;
		}
		/* Preserve drag paths and ordering around clicks. Coalesce only
		 * consecutive hover events from high polling-rate mice. */
		if (event.type == SDL_EVENT_MOUSE_MOTION && !event.motion.state)
		{
			SDL_Event next;
			while (n < 127 && SDL_PeepEvents(&next, 1, SDL_PEEKEVENT,
			       SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1 &&
			       next.type == SDL_EVENT_MOUSE_MOTION && !next.motion.state)
			{
				if (!SDL_PollEvent(&event))
					break;
				n++;
			}
		}
		switch (event.type)
		{
			case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			case SDL_EVENT_QUIT:
				g_user_quit = g_exit_mainloop = True;
				return;
			case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
			case SDL_EVENT_WINDOW_RESTORED:
				sdl_size_changed(SDL_GetTicks());
				break;
			case SDL_EVENT_WINDOW_EXPOSED:
				sdl_expose();
				break;
			case SDL_EVENT_RENDER_DEVICE_RESET:
			case SDL_EVENT_RENDER_TARGETS_RESET:
				sdl_recreate_texture();
				break;
			case SDL_EVENT_CLIPBOARD_UPDATE:
				if (g_rdpclip && !event.clipboard.owner)
					sdl_clip_changed();
				break;
			default:
				sdl_input(&event);
		}
	}
	sdl_probe_tick();
}

/* SDL's event queue has no portable fd. Keep input latency bounded while
 * idle and drain consecutive network updates without sleeping. */
void ui_select(int fd)
{
	while (!g_exit_mainloop)
	{
		ui_pump_events();
		if (g_exit_mainloop)
			return;
		sdl_resize_tick(SDL_GetTicks());
		if (sdl_stats)
		{
			static Uint64 sample;
			Uint64 now = SDL_GetTicks();
			if (now >= sample)
			{
				int queued;
				if (ioctl(fd, FIONREAD, &queued) == 0)
					sdl_max_queued = MAX(sdl_max_queued, queued);
				sample = now + 10;
			}
		}
		int n = fd;
		fd_set readfds, writefds;
		FD_ZERO(&readfds);
		FD_ZERO(&writefds);
		FD_SET(fd, &readfds);
		RD_BOOL timed_out = False;
		struct timeval tv = { 0, sdl_wait_us() };
#ifdef WITH_RDPSND
		rdpsnd_add_fds(&n, &readfds, &writefds, &tv);
#endif
		rdpdr_add_fds(&n, &readfds, &writefds, &tv, &timed_out);
		int ready = select(n + 1, &readfds, &writefds, NULL, &tv);
		if (ready < 0)
		{
			if (errno == EINTR)
				continue;
			logger(GUI, Error, "select: %s", strerror(errno));
			g_exit_mainloop = True;
			return;
		}
#ifdef WITH_RDPSND
		rdpsnd_check_fds(&readfds, &writefds);
#endif
		if (ready || timed_out)
			rdpdr_check_fds(&readfds, &writefds, !ready && timed_out);
		ui_end_update();
		if (FD_ISSET(fd, &readfds))
			return;
	}
}
