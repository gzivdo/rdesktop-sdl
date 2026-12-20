/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rdesktop.h"
#include "ui.h"
#include "bgr.h"

/* Keep one authoritative desktop for RDP raster operations. Upload only
 * modified regions. Resizing the local window never changes this surface. */
SDL_Surface *desktop;
static SDL_Texture *texture;
static SDL_Rect dirty[64];
static int count;
static bool redraw;
static Uint64 last_frame;
bool sdl_stats;
Uint64 sdl_max_pump_ns, sdl_max_send_ns;
int sdl_max_queued;
static Uint64 report_start, upload_bytes, frames, present_ns, max_present_ns;
static Uint32 palette[256];

/* One opt-in measurement per click. Compare actual pixels, not damage
 * bounds: the grid can cause a whole-window refresh with unchanged text. */
static SDL_Rect probe;
static Uint32 baseline[192];
static Uint64 sent_at, changed_at;
static struct {
	Uint64 last_pump, max_gap, rx_start;
	int initial_retrans;
	unsigned reports, updates, field_updates, presents;
	bool refresh;
} sample;

void sdl_probe_cancel(void)
{
	SDL_zero(probe);
	SDL_zero(sample);
	sent_at = changed_at = 0;
	SDL_zeroa(baseline);
}

void sdl_probe_click(SDL_Point point)
{
	sdl_probe_cancel();
	sample.refresh = SDL_GetHintBoolean("RDESKTOP_TEXT_REFRESH", false);
	if (!sample.refresh && !SDL_GetHintBoolean("RDESKTOP_TEXT_LATENCY", false))
		return;
	SDL_Rect area = { point.x - 96, point.y - 8, 192, 16 };
	SDL_Rect bounds = { 0, 0, desktop->w, desktop->h };
	SDL_GetRectIntersection(&area, &bounds, &probe);
}

/* Ignore the unused X byte in XRGB and narrow changes such as a blinking
 * insertion caret. Keep column fingerprints only for the active sample. */
static bool probe_pixels(bool save)
{
	Uint32 columns[SDL_arraysize(baseline)] = { 0 };
	for (int y = 0; y < probe.h; ++y)
	{
		const Uint32 *row = (const Uint32 *)((const uint8 *)desktop->pixels +
		                                      (probe.y + y) * desktop->pitch);
		for (int x = 0; x < probe.w; ++x)
			columns[x] = columns[x] * 16777619u ^ (row[probe.x + x] & 0xffffff);
	}
	if (save)
		memcpy(baseline, columns, sizeof(columns));
	int different = 0;
	for (int x = 0; x < probe.w; ++x)
		if (columns[x] != baseline[x] && ++different >= 3)
			return true;
	return false;
}

void sdl_probe_key(void)
{
	if (probe.w && !sent_at)
	{
		int outq;
		sample.last_pump = sent_at = SDL_GetTicksNS();
		sample.rx_start = tcp_probe_progress(&outq, &sample.initial_retrans);
		probe_pixels(true);
	}
}

bool sdl_probe_pending(void)
{
	return sent_at != 0;
}

/* Report even when there are no frames. A quiet desktop must not make
 * the slowest samples disappear from the log. */
void sdl_probe_tick(void)
{
	static const unsigned deadlines[] = { 250, 1000, 2000, 5000, 10000 };
	if (!sent_at)
		return;
	Uint64 now = SDL_GetTicksNS();
	sample.max_gap = MAX(sample.max_gap, now - sample.last_pump);
	sample.last_pump = now;
	Uint64 elapsed = (now - sent_at) / SDL_NS_PER_MS;
	if (elapsed < deadlines[sample.reports])
		return;
	bool first = !sample.reports;
	while (sample.reports < SDL_arraysize(deadlines) && elapsed >= deadlines[sample.reports])
		++sample.reports;
	bool expired = sample.reports == SDL_arraysize(deadlines);
	int outq, retrans;
	Uint64 bytes = tcp_probe_progress(&outq, &retrans) - sample.rx_start;
	logger(GUI, Notice, "SDL text-probe %s %llu ms rx=%llu rects=%u field=%u frames=%u "
	       "pump_max=%.2f ms outq=%d retrans=%d",
	       expired ? "timeout" : "waiting", (unsigned long long)elapsed,
	       (unsigned long long)bytes, sample.updates, sample.field_updates, sample.presents,
	       sample.max_gap / 1e6, outq,
	       retrans < 0 || sample.initial_retrans < 0 ? -1 : retrans - sample.initial_retrans);
	if (expired)
		sdl_probe_cancel();
	else if (first && sample.refresh && !changed_at)
	{
		logger(GUI, Notice, "SDL text-probe refresh=%s",
		       rdp_refresh_rect(probe) ? "requested" : "unavailable");
	}
}

static void
damage(SDL_Rect r)
{
	if (r.w <= 0 || r.h <= 0)
		return;
	if (sent_at)
		++sample.updates;
	if (sent_at && SDL_HasRectIntersection(&probe, &r))
	{
		++sample.field_updates;
		if (!probe_pixels(false))
			changed_at = 0;
		else if (!changed_at)
			changed_at = SDL_GetTicksNS();
	}
	for (int i = count - 1; i >= 0; --i)
	{
		SDL_Rect box;
		SDL_GetRectUnion(&dirty[i], &r, &box);
		if (box.w * box.h <= dirty[i].w * dirty[i].h + r.w * r.h)
		{
			dirty[i] = box;
			return;
		}
	}
	if (count == (int) SDL_arraysize(dirty))
	{
		/* A grid of small changes can exhaust the list while occupying
		 * only a fraction of the desktop. Bound the fallback upload. */
		for (int i = 0; i < count; ++i)
		{
			SDL_Rect box;
			SDL_GetRectUnion(&dirty[i], &r, &box);
			r = box;
		}
		count = 0;
	}
	dirty[count++] = r;
}

static SDL_Point scroll;

/* Renderer coordinates are physical output pixels. Never use a logical
 * presentation size, a fractional destination or a scaled texture. */
SDL_Point sdl_origin(void)
{
	int w, h;
	if (!SDL_GetRenderOutputSize(renderer, &w, &h))
		sdl_fail("query output size");
	scroll.x = SDL_clamp(scroll.x, 0, MAX(0, desktop->w - w));
	scroll.y = SDL_clamp(scroll.y, 0, MAX(0, desktop->h - h));
	return (SDL_Point) { MAX(0, w - desktop->w) / 2 - scroll.x,
			     MAX(0, h - desktop->h) / 2 - scroll.y };
}

void sdl_pan(int dx, int dy)
{
	scroll.x += dx;
	scroll.y += dy;
	sdl_origin();
	redraw = true;
}

/* A short gap between records isn't necessarily the end of a frame.
 * Cap presentation frequency even when the network queue briefly empties.
 * A first update after an idle period is ready immediately. */
int sdl_wait_us(void)
{
	const int poll_us = 4000;
	if (!count && !redraw)
		return poll_us;
	Uint64 elapsed = SDL_GetTicksNS() - last_frame;
	Uint64 interval = SDL_NS_PER_SECOND / 120;
	if (elapsed >= interval)
		return 0;
	int remaining = (int)((interval - elapsed + 999) / 1000);
	return MIN(remaining, poll_us);
}

void
sdl_present(void)
{
	if (!desktop || (!count && !redraw))
		return;
	Uint64 start = sdl_stats ? SDL_GetTicksNS() : 0;
	for (int i = 0; i < count; ++i)
	{
		SDL_Rect *r = &dirty[i];
		const uint8 *src = (uint8 *) desktop->pixels + r->y * desktop->pitch + 4 * r->x;
		if (sdl_stats)
			upload_bytes += (Uint64)r->w * r->h * 4;
		if (!SDL_UpdateTexture(texture, r, src, desktop->pitch))
			sdl_fail("texture upload");
	}
	SDL_Point origin = sdl_origin();
	SDL_FRect dst = { origin.x, origin.y, desktop->w, desktop->h };
	if (!SDL_RenderClear(renderer) || !SDL_RenderTexture(renderer, texture, NULL, &dst)
	    || !SDL_RenderPresent(renderer))
		sdl_fail("present");
	count = 0;
	redraw = false;
	last_frame = SDL_GetTicksNS();
	if (sent_at)
		++sample.presents;
	if (changed_at)
	{
		logger(GUI, Notice, "SDL text-probe ms: change=%.2f display=%.2f total=%.2f",
		       (changed_at - sent_at) / 1e6, (last_frame - changed_at) / 1e6,
		       (last_frame - sent_at) / 1e6);
		sdl_probe_cancel();
	}
	if (sdl_stats)
	{
		frames++;
		present_ns += last_frame - start;
		max_present_ns = MAX(max_present_ns, last_frame - start);
		Uint64 elapsed = last_frame - report_start;
		if (elapsed >= SDL_NS_PER_SECOND)
		{
			double seconds = (double)elapsed / SDL_NS_PER_SECOND;
			logger(GUI, Notice, "SDL %dx%d %.1f fps, %.2f MiB/s uploaded, %.2f ms/present, "
			       "max ms: pump=%.2f send=%.2f present=%.2f, rx_peak=%d KiB",
			       desktop->w, desktop->h, frames / seconds, upload_bytes / 1048576.0 / seconds,
			       present_ns / (double)frames / 1e6, sdl_max_pump_ns / 1e6,
			       sdl_max_send_ns / 1e6, max_present_ns / 1e6, sdl_max_queued / 1024);
			report_start = last_frame;
			frames = upload_bytes = present_ns = 0;
			sdl_max_pump_ns = sdl_max_send_ns = max_present_ns = 0;
			sdl_max_queued = 0;
		}
	}
}

void ui_begin_update(void) {}

void
ui_end_update(void)
{
	if (!sdl_wait_us())
		sdl_present();
}

void sdl_expose(void) { redraw = true; }

void
sdl_destroy_frame(void)
{
	sdl_probe_cancel();
	if (texture)
		SDL_DestroyTexture(texture);
	if (desktop)
		SDL_DestroySurface(desktop);
	texture = NULL;
	desktop = NULL;
	count = 0;
}

void
ui_resize_window(uint32 width, uint32 height)
{
	sdl_size_received();
	if (desktop && width == (uint32) desktop->w && height == (uint32) desktop->h)
		return;
	if (!width || !height || width > 16384 || height > 16384 ||
	    (uint64) width * height > 64 * 1024 * 1024)
	{
		logger(GUI, Error, "Unsupported remote desktop size %ux%u", width, height);
		exit(EX_PROTOCOL);
	}
	sdl_destroy_frame();
	sdl_stats = SDL_GetHintBoolean("RDESKTOP_STATS", false);
	report_start = SDL_GetTicksNS();
	frames = upload_bytes = present_ns = 0;
	sdl_max_pump_ns = sdl_max_send_ns = max_present_ns = 0;
	sdl_max_queued = 0;
	desktop = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_XRGB8888);
	if (!desktop)
		sdl_fail("desktop allocation");
	scroll = (SDL_Point) { 0, 0 };
	sdl_recreate_texture();
}

void sdl_recreate_texture(void)
{
	if (texture)
		SDL_DestroyTexture(texture);
	texture = SDL_CreateTexture(renderer, desktop->format, SDL_TEXTUREACCESS_STREAMING,
				    desktop->w, desktop->h);
	if (!texture || !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST))
		sdl_fail("desktop texture");
	count = 0;
	damage((SDL_Rect) { 0, 0, desktop->w, desktop->h });
}

void ui_set_clip(int x, int y, int w, int h)
{
	SDL_SetSurfaceClipRect(desktop, &(SDL_Rect) { x, y, w, h });
}

void ui_reset_clip(void) { SDL_SetSurfaceClipRect(desktop, NULL); }

RD_HCOLOURMAP
ui_create_colourmap(COLOURMAP *map)
{
	Uint32 *pixels = xmalloc(sizeof(palette));
	memset(pixels, 0, sizeof(palette));
	for (int i = 0; i < MIN(map->ncolours, 256); ++i)
	{
		COLOURENTRY c = map->colours[i];
		pixels[i] = (c.red << 16) | (c.green << 8) | c.blue;
	}
	return pixels;
}

void ui_destroy_colourmap(RD_HCOLOURMAP map) { xfree(map); }

void ui_set_colourmap(RD_HCOLOURMAP map)
{
	memcpy(palette, map, sizeof(palette));
	ui_destroy_colourmap(map);
}

static SDL_PixelFormat
format(void)
{
	switch (g_server_depth)
	{
		case 15: return SDL_PIXELFORMAT_XRGB1555;
		case 16: return SDL_PIXELFORMAT_RGB565;
		case 24: return SDL_PIXELFORMAT_BGR24;
		case 32: return SDL_PIXELFORMAT_XRGB8888;
		default: return SDL_PIXELFORMAT_UNKNOWN;
	}
}

static void
convert(SDL_Surface *dst, SDL_Rect r, const uint8 *src, int stride)
{
	uint8 *out = (uint8 *) dst->pixels + r.y * dst->pitch + 4 * r.x;
	if (g_server_depth == 24)
	{
		bgr_to_xrgb(out, dst->pitch, src, stride, r.w, r.h);
		return;
	}
	if (g_server_depth == 15 || g_server_depth == 16)
	{
		if (!SDL_ConvertPixels(r.w, r.h, format(), src, stride, dst->format, out, dst->pitch))
			sdl_fail("bitmap conversion");
		return;
	}
	for (int y = 0; y < r.h; ++y)
	{
		const uint8 *p = src + y * stride;
		Uint32 *d = (Uint32 *) (out + y * dst->pitch);
		if (g_server_depth == 32)
			memcpy(d, p, r.w * 4);
		else
			for (int x = 0; x < r.w; ++x)
				d[x] = palette[p[x]];
	}
}

static void
paint(int x, int y, int cx, int cy, int width, int height, const uint8 *data, int stride)
{
	if (x < 0 || y < 0 || x >= desktop->w || y >= desktop->h)
		return;
	SDL_Rect r = { x, y, MIN(MIN(cx, width), desktop->w - x),
			    MIN(MIN(cy, height), desktop->h - y) };
	if (r.w <= 0 || r.h <= 0)
		return;
	convert(desktop, r, data, stride);
	damage(r);
}

void
ui_paint_bitmap(int x, int y, int cx, int cy, int width, int height, uint8 *data)
{
	paint(x, y, cx, cy, width, height, data, width * ((g_server_depth + 7) / 8));
}

void
sdl_paint_bottom_up(int x, int y, int cx, int cy, int width, int height, const uint8 *data)
{
	int stride = width * ((g_server_depth + 7) / 8);
	paint(x, y, cx, cy, width, height, data + (height - 1) * stride, -stride);
}

RD_HBITMAP
ui_create_bitmap(int width, int height, uint8 *data)
{
	SDL_Surface *bitmap = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_XRGB8888);
	if (!bitmap)
		sdl_fail("bitmap cache");
	convert(bitmap, (SDL_Rect) { 0, 0, width, height }, data, width * ((g_server_depth + 7) / 8));
	return bitmap;
}

void ui_destroy_bitmap(RD_HBITMAP bitmap) { SDL_DestroySurface(bitmap); }

static bool
clip(SDL_Rect *r)
{
	SDL_Rect bounds;
	SDL_GetSurfaceClipRect(desktop, &bounds);
	return SDL_GetRectIntersection(&bounds, r, r);
}

void
ui_rect(int x, int y, int cx, int cy, uint32 colour)
{
	SDL_Rect r = { x, y, cx, cy };
	if (!clip(&r))
		return;
	if (g_server_depth == 8)
		colour = palette[colour & 255];
	else if (g_server_depth <= 16)
	{
		uint16 pixel = colour;
		if (!SDL_ConvertPixels(1, 1, format(), &pixel, 2, desktop->format, &colour, 4))
			sdl_fail("colour conversion");
	}
	else
		colour = ((colour & 255) << 16) | (colour & 0xff00) | ((colour >> 16) & 255);
	SDL_FillSurfaceRect(desktop, &r, colour);
	damage(r);
}

/* A ROP2 opcode is a four-bit truth table indexed by (source, destination).
 * Traverse overlapping screen copies in memmove order. */
static void
blit(uint8 op, SDL_Rect r, SDL_Surface *src, int sx, int sy)
{
	sx -= r.x;
	sy -= r.y;
	if (!clip(&r))
		return;
	SDL_Rect source_bounds = { -sx, -sy, src->w, src->h };
	if (!SDL_GetRectIntersection(&r, &source_bounds, &r))
		return;
	int dy = src == desktop && sy < 0 ? -1 : 1;
	int dx = src == desktop && sy == 0 && sx < 0 ? -1 : 1;
	for (int row = 0; row < r.h; row++)
	{
		int y = r.y + (dy > 0 ? row : r.h - row - 1);
		Uint32 *d = (Uint32 *) desktop->pixels + y * (desktop->pitch / 4) + r.x;
		Uint32 *s = (Uint32 *) src->pixels + (y + sy) * (src->pitch / 4) + (r.x + sx);
		if (op == ROP2_COPY)
			memmove(d, s, r.w * 4);
		else
			for (int col = 0; col < r.w; col++)
			{
				int i = dx > 0 ? col : r.w - col - 1;
				Uint32 a = s[i], b = d[i];
				d[i] = ((op & 1) ? ~a & ~b : 0) | ((op & 2) ? ~a & b : 0) |
				       ((op & 4) ? a & ~b : 0) | ((op & 8) ? a & b : 0);
			}
	}
	damage(r);
}

void ui_destblt(uint8 op, int x, int y, int w, int h)
{
	blit(op, (SDL_Rect) { x, y, w, h }, desktop, x, y);
}

void ui_screenblt(uint8 op, int x, int y, int w, int h, int sx, int sy)
{
	blit(op, (SDL_Rect) { x, y, w, h }, desktop, sx, sy);
}

void ui_memblt(uint8 op, int x, int y, int w, int h, RD_HBITMAP bitmap, int sx, int sy)
{
	if (bitmap)
		blit(op, (SDL_Rect) { x, y, w, h }, bitmap, sx, sy);
}
