/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rdesktop.h"
#include "ui.h"

extern RD_BOOL g_sendmotion, g_local_cursor, g_numlock_sync, g_grab_keyboard;
static bool pressed[SDL_SCANCODE_COUNT];
static SDL_Keymod watched;
static const SDL_Keymod masks[] = {
	SDL_KMOD_LCTRL, SDL_KMOD_LSHIFT, SDL_KMOD_LALT, SDL_KMOD_LGUI,
	SDL_KMOD_RCTRL, SDL_KMOD_RSHIFT, SDL_KMOD_RALT | SDL_KMOD_MODE, SDL_KMOD_RGUI
};
static bool numlock, debug_input;
static unsigned received, sent, repaired;
static uint16 buttons;
static SDL_Point pointer;

/* SDL applies a keyboard grab only while the window has keyboard focus.
 * The mouse remains free so a click can switch to another application. */
void sdl_keyboard_grab(bool enable)
{
	static bool warned;
	if (!SDL_SetWindowKeyboardGrab(window, enable && g_grab_keyboard) && !warned)
	{
		logger(GUI, Warning, "SDL keyboard grab unavailable: %s", SDL_GetError());
		warned = true;
	}
}

/* SDL USB usages -> PC set 1. Bit 7 denotes the E0 prefix. Physical
 * scancodes keep shortcuts and Windows layout switching independent of IME. */
static const uint8 codes[SDL_SCANCODE_COUNT] = {
	[SDL_SCANCODE_A] = 0x1e,0x30,0x2e,0x20,0x12,0x21,0x22,0x23,0x17,0x24,
		0x25,0x26,0x32,0x31,0x18,0x19,0x10,0x13,0x1f,0x14,0x16,0x2f,0x11,0x2d,0x15,0x2c,
	[SDL_SCANCODE_1] = 2,3,4,5,6,7,8,9,10,11,
	[SDL_SCANCODE_RETURN] = 0x1c,0x01,0x0e,0x0f,0x39,0x0c,0x0d,0x1a,0x1b,0x2b,0x2b,
		0x27,0x28,0x29,0x33,0x34,0x35,0x3a,
	[SDL_SCANCODE_F1] = 0x3b,0x3c,0x3d,0x3e,0x3f,0x40,0x41,0x42,0x43,0x44,0x57,0x58,
	[SDL_SCANCODE_PRINTSCREEN] = 0xb7,0x46,
	[SDL_SCANCODE_INSERT] = 0xd2,0xc7,0xc9,0xd3,0xcf,0xd1,0xcd,0xcb,0xd0,0xc8,
	[SDL_SCANCODE_NUMLOCKCLEAR] = 0x45,0xb5,0x37,0x4a,0x4e,0x9c,
	[SDL_SCANCODE_KP_1] = 0x4f,0x50,0x51,0x4b,0x4c,0x4d,0x47,0x48,0x49,0x52,0x53,
	[SDL_SCANCODE_NONUSBACKSLASH] = 0x56,0xdd,
	[SDL_SCANCODE_LCTRL] = 0x1d,0x2a,0x38,0xdb,0x9d,0x36,0xb8,0xdc
};

unsigned int read_keyboard_state(void) { return SDL_GetModState(); }
uint16 ui_get_numlock_state(unsigned int state) { return state & SDL_KMOD_NUM ? KBD_FLAG_NUMLOCK : 0; }

static void report(const char *reason)
{
	if (debug_input)
		logger(GUI, Notice, "SDL input %s focus=%d events=%u scancodes=%u repaired=%u",
		       reason, window && SDL_GetKeyboardFocus() == window, received, sent, repaired);
}

static void send_input(uint16 type, uint16 flags, uint16 p1, uint16 p2)
{
	Uint64 start = sdl_stats ? SDL_GetTicksNS() : 0;
	rdp_send_input(SDL_GetTicks(), type, flags, p1, p2);
	if (sdl_stats)
	{
		Uint64 elapsed = SDL_GetTicksNS() - start;
		sdl_max_send_ns = MAX(sdl_max_send_ns, elapsed);
	}
}

static void sync_locks(SDL_Keymod mod, const char *reason)
{
	uint16 locks = 0;
	if (g_numlock_sync)
		numlock = (mod & SDL_KMOD_NUM) != 0;
	if (numlock)
		locks |= KBD_FLAG_NUMLOCK;
	if (mod & SDL_KMOD_CAPS)
		locks |= KBD_FLAG_CAPITAL;
	if (mod & SDL_KMOD_SCROLL)
		locks |= KBD_FLAG_SCROLL;
	rdp_send_input(0, RDP_INPUT_SYNCHRONIZE, 0, locks, 0);
	report(reason);
}

void sdl_keyboard_sync(const char *reason)
{
	sdl_probe_cancel();
	SDL_zeroa(pressed);
	watched = 0;
	debug_input = SDL_GetHintBoolean("RDESKTOP_INPUT_DEBUG", false);
	sync_locks(SDL_GetModState(), reason);
}

static void sync_numlock(SDL_Keymod mod)
{
	if (!g_numlock_sync || numlock == ((mod & SDL_KMOD_NUM) != 0))
		return;
	/* Synchronize releases every key on the server. Defer a lock change
	 * during a chord until all forwarded keys have been released. */
	for (unsigned i = 0; i < SDL_arraysize(pressed); ++i)
		if (pressed[i])
			return;
	sync_locks(mod, "numlock");
}

void sdl_input_reset(void)
{
	SDL_zeroa(pressed);
	watched = 0;
	buttons = 0;
	numlock = false;
	received = sent = repaired = 0;
}

static void key(SDL_Scancode sc, bool down)
{
	if ((unsigned)sc >= SDL_arraysize(codes) || !codes[sc] || (!down && !pressed[sc]))
		return;
	uint16 flags = down ? RDP_KEYPRESS : RDP_KEYRELEASE;
	if (codes[sc] & 128)
		flags |= KBD_FLAG_EXT;
	if (sc == SDL_SCANCODE_NUMLOCKCLEAR && down && !pressed[sc])
		numlock = !numlock;
	if (!down && sc >= SDL_SCANCODE_LCTRL && sc <= SDL_SCANCODE_RGUI)
		watched &= ~masks[sc - SDL_SCANCODE_LCTRL];
	pressed[sc] = down;
	sent++;
	send_input(RDP_INPUT_SCANCODE, flags, codes[sc] & 127, 0);
}

/* During an X11 keyboard grab XKB can update the modifier mask without
 * delivering KeyRelease or FocusOut. Never synthesize a press. */
static void reconcile(SDL_Keymod mod, SDL_Scancode current)
{
	for (unsigned i = 0; i < SDL_arraysize(masks); i++)
	{
		SDL_Scancode sc = SDL_SCANCODE_LCTRL + i;
		if ((watched & masks[i]) && sc != current && !(mod & masks[i]))
		{
			key(sc, false);
			repaired++;
			report("modifier-release");
		}
	}
}

void sdl_input_idle(void)
{
	/* SDL_GetModState includes later events from the same pump. Only use
	 * it after the queue drains, never between a queued Ctrl and C. */
	if (SDL_GetKeyboardFocus() != window)
		return;
	SDL_Keymod mod = SDL_GetModState();
	if (!watched && (!g_numlock_sync || numlock == ((mod & SDL_KMOD_NUM) != 0)))
		return;
	if (SDL_HasEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP))
		return;
	reconcile(mod, SDL_SCANCODE_UNKNOWN);
	sync_numlock(mod);
}

bool sdl_map_pointer(float x, float y, SDL_Point *out)
{
	SDL_Point origin = sdl_origin();
	float px, py;
	if (!SDL_RenderCoordinatesFromWindow(renderer, x, y, &px, &py))
		return false;
	int rx = (int) SDL_floorf(px) - origin.x;
	int ry = (int) SDL_floorf(py) - origin.y;
	out->x = SDL_clamp(rx, 0, desktop->w - 1);
	out->y = SDL_clamp(ry, 0, desktop->h - 1);
	return rx == out->x && ry == out->y;
}

void ui_move_pointer(int x, int y)
{
	SDL_Point origin = sdl_origin();
	float wx, wy;
	if (SDL_RenderCoordinatesToWindow(renderer, origin.x + x, origin.y + y, &wx, &wy))
		SDL_WarpMouseInWindow(window, wx, wy);
}

static void mouse(uint16 flags)
{
	send_input(RDP_INPUT_MOUSE, flags, pointer.x, pointer.y);
}

void sdl_input(const SDL_Event *e)
{
	static const uint16 button[] = { 0, MOUSE_FLAG_BUTTON1, MOUSE_FLAG_BUTTON3, MOUSE_FLAG_BUTTON2 };
	switch (e->type)
	{
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			sdl_keyboard_grab(true);
			sdl_keyboard_sync("focus-in");
			break;
		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
			/* SDL X11 drops the native grab on LeaveNotify in windowed
			 * mode. Restore it if only the pointer crossed the border. */
			if (SDL_GetKeyboardFocus() == window && SDL_GetWindowKeyboardGrab(window) &&
			    !g_fullscreen && !strcmp(SDL_GetCurrentVideoDriver(), "x11"))
			{
				sdl_keyboard_grab(false);
				sdl_keyboard_grab(true);
			}
			break;
		case SDL_EVENT_KEYBOARD_REMOVED:
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST)
				sdl_keyboard_grab(false);
			sdl_probe_cancel();
			for (int i = 0; i < SDL_SCANCODE_COUNT; i++)
				if (pressed[i])
					key(i, false);
			for (int i = 1; i <= 3; i++)
				if (buttons & button[i])
					mouse(button[i]);
			buttons = 0;
			report("release-all");
			break;
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
			received++;
			if (watched)
				reconcile(e->key.mod, e->key.scancode);
			/* Use the lock mask for this event, even when Num Lock and a
			 * keypad digit arrive together. Do not also toggle it by scancode. */
			sync_numlock(e->key.mod);
			if (g_numlock_sync && e->key.scancode == SDL_SCANCODE_NUMLOCKCLEAR)
				break;
			/* A physical modifier can be remapped to an ordinary key. */
			if (e->key.down && e->key.scancode >= SDL_SCANCODE_LCTRL &&
			    e->key.scancode <= SDL_SCANCODE_RGUI)
				watched |= e->key.mod & masks[e->key.scancode - SDL_SCANCODE_LCTRL];
			if (e->key.down && e->key.scancode == SDL_SCANCODE_RETURN &&
			    (e->key.mod & SDL_KMOD_CTRL) && (e->key.mod & SDL_KMOD_ALT))
			{
				if (!e->key.repeat && SDL_SetWindowFullscreen(window, !g_fullscreen))
					g_fullscreen = !g_fullscreen;
				break;
			}
			if (g_grab_keyboard && e->key.down && e->key.scancode == SDL_SCANCODE_G &&
			    (e->key.mod & SDL_KMOD_CTRL) && (e->key.mod & SDL_KMOD_ALT))
			{
				if (!e->key.repeat)
					sdl_keyboard_grab(!SDL_GetWindowKeyboardGrab(window));
				break;
			}
			key(e->key.scancode, e->key.down);
			if (e->key.down && !e->key.repeat &&
			    e->key.scancode >= SDL_SCANCODE_A && e->key.scancode <= SDL_SCANCODE_0 &&
			    !(e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
				sdl_probe_key();
			break;
		case SDL_EVENT_MOUSE_MOTION:
			if ((sdl_map_pointer(e->motion.x, e->motion.y, &pointer) || buttons) && g_sendmotion)
				mouse(MOUSE_FLAG_MOVE);
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		{
			if (e->button.down)
			{
				report("click");
				if (SDL_GetKeyboardFocus() != window)
					SDL_RaiseWindow(window);
				if (e->button.button == SDL_BUTTON_X1 ||
				    (e->button.button == SDL_BUTTON_MIDDLE &&
				     e->button.x >= 0 && e->button.x < 32 &&
				     e->button.y >= 0 && e->button.y < 32))
				{
					SDL_ResetKeyboard();
					sdl_keyboard_sync("manual");
					break;
				}
			}
			if (e->button.button >= SDL_arraysize(button))
				break;
			uint16 flag = button[e->button.button];
			bool inside = sdl_map_pointer(e->button.x, e->button.y, &pointer);
			if (e->button.down && inside)
			{
				buttons |= flag;
				mouse(flag | MOUSE_FLAG_DOWN);
				if (e->button.button == SDL_BUTTON_LEFT)
					sdl_probe_click(pointer);
			}
			else if (!e->button.down && (buttons & flag))
			{
				buttons &= ~flag;
				mouse(flag);
			}
			break;
		}
		case SDL_EVENT_MOUSE_WHEEL:
		{
			float dy = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
			SDL_Keymod mod = SDL_GetModState();
			if ((mod & SDL_KMOD_CTRL) && (mod & SDL_KMOD_ALT))
			{
				int delta = (int) (-dy * 72);
				sdl_pan(mod & SDL_KMOD_SHIFT ? delta : 0, mod & SDL_KMOD_SHIFT ? 0 : delta);
			}
			else if (sdl_map_pointer(e->wheel.mouse_x, e->wheel.mouse_y, &pointer))
			{
				static float remainder;
				remainder += dy;
				while (SDL_fabsf(remainder) >= 1)
				{
					mouse(remainder > 0 ? MOUSE_FLAG_BUTTON4 : MOUSE_FLAG_BUTTON5);
					remainder += remainder > 0 ? -1 : 1;
				}
			}
			break;
		}
	}
}

void ui_set_cursor(RD_HCURSOR cursor)
{
	if (!g_local_cursor)
	{
		SDL_SetCursor(cursor ? cursor : SDL_GetDefaultCursor());
		SDL_ShowCursor();
	}
}

void ui_set_standard_cursor(void) { ui_set_cursor(NULL); }
void ui_set_null_cursor(void) { if (!g_local_cursor) SDL_HideCursor(); }
void ui_destroy_cursor(RD_HCURSOR cursor) { if (cursor) SDL_DestroyCursor(cursor); }

void sdl_cursor(int x, int y, int w, int h, uint8 *mask, size_t masklen,
		uint8 *data, size_t datalen, int bpp, uint16 index)
{
	if (g_local_cursor)
		return;
	if (!w || !h || w > 384 || h > 384 || (bpp != 24 && bpp != 32))
		return ui_set_standard_cursor();
	size_t step = (w * (bpp / 8) + 1) & ~1;
	size_t mstep = ((w + 15) / 16) * 2;
	if (step * h > datalen || (bpp == 24 && mstep * h > masklen))
		return ui_set_standard_cursor();
	SDL_Surface *image = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
	if (!image)
		return;
	for (int j = 0; j < h; ++j)
	{
		Uint32 *dst = (Uint32 *) image->pixels + (h - j - 1) * (image->pitch / 4);
		for (int i = 0; i < w; ++i)
		{
			const uint8 *p = data + j * step + i * (bpp / 8);
			Uint32 alpha = bpp == 32 ? p[3] : (mask[j * mstep + i / 8] & (128 >> (i % 8))) ? 0 : 255;
			dst[i] = (alpha << 24) | (p[2] << 16) | (p[1] << 8) | p[0];
		}
	}
	SDL_Cursor *cursor = SDL_CreateColorCursor(image, MIN(x, w - 1), MIN(y, h - 1));
	SDL_DestroySurface(image);
	ui_set_cursor(cursor);
	if (cursor)
		cache_put_cursor(index, cursor);
}
