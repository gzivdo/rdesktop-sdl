/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RDESKTOP_SDL_UI_H
#define RDESKTOP_SDL_UI_H

#include <SDL3/SDL.h>

extern SDL_Window *window;
extern SDL_Renderer *renderer;
extern SDL_Surface *desktop;
extern RD_BOOL g_exit_mainloop, g_user_quit, g_rdpclip, g_fullscreen;
extern int g_server_depth, g_view_width, g_view_height;

void sdl_size_changed(Uint64 now);
void sdl_size_received(void);
void sdl_resize_tick(Uint64 now);
void sdl_fail(const char *operation);
extern bool sdl_stats;
extern Uint64 sdl_max_pump_ns, sdl_max_send_ns;
extern int sdl_max_queued;
int sdl_wait_us(void);
void sdl_recreate_texture(void);
void sdl_pan(int dx, int dy);
SDL_Point sdl_origin(void);
void sdl_present(void);
void sdl_paint_bottom_up(int x, int y, int cx, int cy, int width, int height, const uint8 *data);
void sdl_expose(void);
void sdl_destroy_frame(void);
bool sdl_map_pointer(float x, float y, SDL_Point *out);
void sdl_input(const SDL_Event *event);
void sdl_input_idle(void);
void sdl_input_reset(void);
void sdl_probe_click(SDL_Point point);
void sdl_probe_key(void);
void sdl_probe_cancel(void);
bool sdl_probe_pending(void);
void sdl_probe_tick(void);
bool rdp_refresh_rect(SDL_Rect area);
void sdl_keyboard_sync(const char *reason);
void sdl_keyboard_grab(bool enable);
void sdl_clip_changed(void);
void sdl_clip_reset(void);
void sdl_cursor(int x, int y, int w, int h, uint8 *mask, size_t masklen,
		uint8 *data, size_t datalen, int bpp, uint16 index);
#endif
