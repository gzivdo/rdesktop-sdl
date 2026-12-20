/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include "rdesktop.h"
#include "sdl/ui.h"
#include <X11/Xlib.h>
#include <X11/keysym.h>

static bool remote[256];
static bool ctrl_at_a;
static bool win_at_r;
static unsigned syncs, scans, clicks;
static uint16 locks;
static bool numlock_at_digit;

void __wrap_rdp_send_input(uint32 time, uint16 type, uint16 flags, uint16 p1, uint16 p2)
{
	(void)time;
	(void)p2;
	if (type == RDP_INPUT_SYNCHRONIZE)
	{
		memset(remote, 0, sizeof(remote));
		locks = p1;
		syncs++;
	}
	else if (type == RDP_INPUT_SCANCODE)
	{
		assert(p1 < 128);
		if (p1 == 0x1e && !(flags & KBD_FLAG_UP))
			ctrl_at_a = remote[0x1d];
		if (p1 == 0x13 && !(flags & KBD_FLAG_UP))
			win_at_r = remote[0xdb];
		if (p1 == 0x4f && !(flags & KBD_FLAG_UP))
			numlock_at_digit = (locks & KBD_FLAG_NUMLOCK) != 0;
		remote[p1 | ((flags & KBD_FLAG_EXT) ? 128 : 0)] = !(flags & KBD_FLAG_UP);
		scans++;
	}
	else if (type == RDP_INPUT_MOUSE && (flags & MOUSE_FLAG_DOWN))
		clicks++;
}

static void pump_input(Display *d)
{
	XSync(d, False);
	SDL_Event e;
	while (SDL_PollEvent(&e))
		sdl_input(&e);
	sdl_input_idle();
}

/* Run only on the private Xvfb started by sdl-displays.sh. */
static void x11_input_test(void)
{
	SDL_SharedObject *xtst = SDL_LoadObject("libXtst.so.6");
	assert(xtst);
	typedef int (*FakeKey)(Display *, unsigned int, Bool, unsigned long);
	FakeKey fake = (FakeKey) SDL_LoadFunction(xtst, "XTestFakeKeyEvent");
	assert(fake);
	Display *d = XOpenDisplay(NULL);
	assert(d);
	Window win = SDL_GetNumberProperty(SDL_GetWindowProperties(window),
	                                   SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
	Window other = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 20, 20, 0, 0, 0);
	XMapWindow(d, other);
	XSetInputFocus(d, win, RevertToParent, CurrentTime);
	pump_input(d);
	assert(SDL_GetKeyboardFocus() == window);
	KeyCode ctrl = XKeysymToKeycode(d, XK_Control_L);
	KeyCode a = XKeysymToKeycode(d, XK_a);
	KeyCode num = XKeysymToKeycode(d, XK_Num_Lock);
	KeyCode digit = XKeysymToKeycode(d, XK_KP_1);
	assert(num && digit);
	for (int i = 0; i < 2; ++i)
	{
		bool initial = (SDL_GetModState() & SDL_KMOD_NUM) != 0;
		unsigned old_scans = scans;
		fake(d, num, True, 0);
		fake(d, num, False, 0);
		fake(d, digit, True, 0);
		fake(d, digit, False, 0);
		pump_input(d);
		assert(((SDL_GetModState() & SDL_KMOD_NUM) != 0) != initial);
		assert(numlock_at_digit != initial && scans == old_scans + 2);
		XSetInputFocus(d, other, RevertToParent, CurrentTime);
		pump_input(d);
		fake(d, num, True, 0);
		fake(d, num, False, 0);
		pump_input(d);
		XSetInputFocus(d, win, RevertToParent, CurrentTime);
		pump_input(d);
		assert(((locks & KBD_FLAG_NUMLOCK) != 0) == initial);
	}
	puts("X11 Num Lock, keypad and focus PASS");
	/* Model a desktop shortcut registered on the root window. */
	extern RD_BOOL g_grab_keyboard;
	assert(g_grab_keyboard && SDL_GetWindowKeyboardGrab(window));
	KeyCode super = XKeysymToKeycode(d, XK_Super_L);
	KeyCode r = XKeysymToKeycode(d, XK_r);
	assert(super && r);
	XGrabKey(d, r, Mod4Mask, DefaultRootWindow(d), False, GrabModeAsync, GrabModeAsync);
	for (int outside = 0; outside <= 1; ++outside)
	{
		XWarpPointer(d, None, outside ? other : win, 0, 0, 0, 0, 10, 10);
		pump_input(d);
		win_at_r = false;
		fake(d, super, True, 0);
		fake(d, r, True, 0);
		fake(d, r, False, 0);
		fake(d, super, False, 0);
		pump_input(d);
		assert(win_at_r && !remote[0xdb] && !remote[0x13]);
	}
	KeyCode alt = XKeysymToKeycode(d, XK_Alt_L);
	KeyCode g = XKeysymToKeycode(d, XK_g);
	for (int enabled = 0; enabled <= 1; ++enabled)
	{
		unsigned before = scans;
		fake(d, ctrl, True, 0);
		fake(d, alt, True, 0);
		fake(d, g, True, 0);
		fake(d, g, False, 0);
		fake(d, alt, False, 0);
		fake(d, ctrl, False, 0);
		pump_input(d);
		assert(SDL_GetWindowKeyboardGrab(window) == (bool)enabled);
		assert(scans == before + 4 && !remote[0x1d] && !remote[0x38]);
	}
	XSetInputFocus(d, other, RevertToParent, CurrentTime);
	pump_input(d);
	assert(SDL_GetKeyboardFocus() != window);
	assert(XGrabKeyboard(d, other, False, GrabModeAsync, GrabModeAsync, CurrentTime)
	       == GrabSuccess);
	XUngrabKeyboard(d, CurrentTime);
	g_grab_keyboard = False; /* -K */
	XSetInputFocus(d, win, RevertToParent, CurrentTime);
	pump_input(d);
	assert(!SDL_GetWindowKeyboardGrab(window));
	win_at_r = false;
	fake(d, super, True, 0);
	fake(d, r, True, 0);
	fake(d, r, False, 0);
	fake(d, super, False, 0);
	pump_input(d);
	XEvent event;
	assert(!win_at_r && XCheckTypedEvent(d, KeyPress, &event) && event.xkey.keycode == r);
	XUngrabKey(d, r, Mod4Mask, DefaultRootWindow(d));
	puts("X11 Win+R, focus release and -K PASS");
	for (int i = 0; i < 32; i++)
	{
		fake(d, ctrl, True, 0);
		pump_input(d);
		assert(remote[0x1d]);
		assert(XGrabKeyboard(d, other, False, GrabModeAsync, GrabModeAsync, CurrentTime)
		       == GrabSuccess);
		fake(d, ctrl, False, 0);
		XUngrabKeyboard(d, CurrentTime);
		if (i % 2)
			pump_input(d);
		fake(d, a, True, 0);
		pump_input(d);
		assert(SDL_GetKeyboardFocus() == window);
		assert(!ctrl_at_a && !remote[0x1d] && remote[0x1e]);
		fake(d, a, False, 0);
		/* A genuine Ctrl+A delivered within one pump must still work. */
		fake(d, ctrl, True, 0);
		fake(d, a, True, 0);
		fake(d, a, False, 0);
		fake(d, ctrl, False, 0);
		pump_input(d);
		assert(ctrl_at_a && !remote[0x1d] && !remote[0x1e]);
	}
	fake(d, ctrl, True, 0);
	pump_input(d);
	XSetInputFocus(d, other, RevertToParent, CurrentTime);
	pump_input(d);
	assert(!remote[0x1d]);
	fake(d, ctrl, False, 0);
	unsigned before = syncs;
	XSetInputFocus(d, win, RevertToParent, CurrentTime);
	pump_input(d);
	assert(syncs > before);
	XDestroyWindow(d, other);
	g_grab_keyboard = True;
	XCloseDisplay(d);
	SDL_UnloadObject(xtst);
	puts("X11 keyboard grab PASS");
}

static void input_test(void)
{
	extern RD_BOOL g_numlock_sync;
	SDL_Keymod saved = SDL_GetModState();
	assert(g_numlock_sync);
	SDL_SetModState(SDL_KMOD_NUM | SDL_KMOD_CAPS | SDL_KMOD_SCROLL);
	sdl_keyboard_sync("test");
	assert(locks == (KBD_FLAG_NUMLOCK | KBD_FLAG_CAPITAL | KBD_FLAG_SCROLL));
	SDL_Event num = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                         .scancode = SDL_SCANCODE_NUMLOCKCLEAR,
	                         .mod = SDL_KMOD_CAPS | SDL_KMOD_SCROLL } };
	unsigned old_scans = scans, old_syncs = syncs;
	sdl_input(&num);
	num.key.repeat = true;
	sdl_input(&num);
	num.key.repeat = false;
	num.key.down = false;
	num.type = SDL_EVENT_KEY_UP;
	sdl_input(&num);
	assert(locks == (KBD_FLAG_CAPITAL | KBD_FLAG_SCROLL));
	assert(scans == old_scans && syncs == old_syncs + 1);
	SDL_Event shift = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                           .scancode = SDL_SCANCODE_LSHIFT, .mod = SDL_KMOD_LSHIFT } };
	sdl_input(&shift);
	num.key.mod = SDL_KMOD_LSHIFT | SDL_KMOD_NUM;
	sdl_input(&num);
	assert(remote[0x2a] && !(locks & KBD_FLAG_NUMLOCK));
	shift.type = SDL_EVENT_KEY_UP;
	shift.key.down = false;
	shift.key.mod = SDL_KMOD_NUM;
	sdl_input(&shift);
	SDL_Event digit = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                           .scancode = SDL_SCANCODE_KP_1, .mod = SDL_KMOD_NUM } };
	sdl_input(&digit);
	assert(numlock_at_digit && !remote[0x2a]);
	digit.type = SDL_EVENT_KEY_UP;
	digit.key.down = false;
	sdl_input(&digit);
	g_numlock_sync = False;
	SDL_SetModState(0);
	SDL_Event ctrl = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                         .scancode = SDL_SCANCODE_RCTRL, .mod = SDL_KMOD_RCTRL } };
	SDL_Event letter = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                           .scancode = SDL_SCANCODE_A } };
	sdl_input(&ctrl);
	assert(remote[0x9d]);
	sdl_input(&letter);
	assert(!remote[0x9d] && remote[0x1e]);
	sdl_input(&(SDL_Event){ .type = SDL_EVENT_WINDOW_FOCUS_LOST });
	assert(!remote[0x1e]);
	remote[0x38] = true;
	sdl_input(&(SDL_Event){ .type = SDL_EVENT_WINDOW_FOCUS_GAINED });
	assert(!remote[0x38] && locks == KBD_FLAG_NUMLOCK);
	unsigned before = scans;
	ctrl.type = SDL_EVENT_KEY_UP;
	ctrl.key.down = false;
	sdl_input(&ctrl);
	assert(scans == before);
	SDL_Event click = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN, .down = true,
	                              .button = SDL_BUTTON_MIDDLE, .x = 8, .y = 8 } };
	unsigned old_clicks = clicks;
	sdl_input(&letter);
	sdl_input(&click);
	assert(!remote[0x1e] && clicks == old_clicks);
	click.button.x = click.button.y = 100;
	click.button.button = SDL_BUTTON_X1;
	sdl_input(&letter);
	sdl_input(&click);
	assert(!remote[0x1e] && clicks == old_clicks);
	click.button.button = SDL_BUTTON_MIDDLE;
	sdl_input(&click);
	assert(clicks == old_clicks + 1);
	click.type = SDL_EVENT_MOUSE_BUTTON_UP;
	click.button.down = false;
	sdl_input(&click);
	SDL_SetModState(saved);
	g_numlock_sync = True;
	sdl_input_reset();
	puts("SDL keyboard and mouse recovery PASS");
}

static Uint64 fake_ns;
static unsigned refreshes;

Uint64 __real_SDL_GetTicksNS(void);
Uint64 __wrap_SDL_GetTicksNS(void)
{
	return fake_ns ? fake_ns : __real_SDL_GetTicksNS();
}

STREAM __wrap_sec_init(uint32 flags, int maxlen)
{
	(void)flags;
	return s_alloc(maxlen);
}

void __wrap_sec_send(STREAM s, uint32 flags)
{
	(void)flags;
	/* One inclusive rectangle around (200, 120), sent as a data PDU. */
	const uint8 expected[] = { 1,0,0,0, 104,0, 112,0, 39,1, 127,0 };
	assert(s_length(s) == 30 && s->data[14] == 0x21);
	assert(!memcmp(s->data + 18, expected, sizeof(expected)));
	refreshes++;
}

static void delayed_probe_test(void)
{
	extern bool g_refresh_rect_supported;
	extern uint16 g_session_width, g_session_height;
	extern uint32 g_rdp_shareid;
	g_session_width = 640;
	g_session_height = 480;
	g_rdp_shareid = 1;
	SDL_Point p = { 200, 120 };
	fake_ns = SDL_GetTicksNS();
	assert(SDL_SetHintWithPriority("RDESKTOP_TEXT_REFRESH", "1", SDL_HINT_OVERRIDE));
	sdl_probe_click(p);
	sdl_probe_key();
	fake_ns += SDL_MS_TO_NS(300);
	sdl_probe_tick();
	assert(!refreshes); /* unsupported */
	sdl_probe_cancel();
	g_refresh_rect_supported = true;
	assert(!rdp_refresh_rect((SDL_Rect){ 620, 470, 40, 20 }));
	sdl_probe_click(p);
	sdl_probe_key();
	unsigned before = scans;
	for (int ms = 1; ms <= 2100; ++ms)
	{
		fake_ns += SDL_NS_PER_MS;
		sdl_probe_tick();
		assert(refreshes == (ms >= 250 ? 1u : 0u));
	}
	assert(sdl_probe_pending() && before == scans);
	ui_rect(200, 114, 8, 12, 0xff00);
	sdl_present();
	assert(!sdl_probe_pending());
	assert(SDL_SetHintWithPriority("RDESKTOP_TEXT_REFRESH", "0", SDL_HINT_OVERRIDE));
	sdl_probe_click(p);
	sdl_probe_key();
	fake_ns += SDL_MS_TO_NS(500);
	sdl_probe_tick();
	assert(refreshes == 1 && sdl_probe_pending());
	fake_ns += SDL_MS_TO_NS(9500);
	sdl_probe_tick();
	assert(!sdl_probe_pending() && refreshes == 1);
	g_refresh_rect_supported = false;
	g_rdp_shareid = g_session_width = g_session_height = 0;
	fake_ns = 0;
	SDL_ResetHint("RDESKTOP_TEXT_REFRESH");
	puts("Delayed text and single refresh PASS");
}

static void text_probe_test(void)
{
	assert(SDL_SetHintWithPriority("RDESKTOP_TEXT_LATENCY", "1", SDL_HINT_OVERRIDE));
	float wx, wy;
	SDL_Point origin = sdl_origin();
	assert(SDL_RenderCoordinatesToWindow(renderer, origin.x + 200, origin.y + 120, &wx, &wy));
	SDL_Event click = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN, .down = true,
	                              .button = SDL_BUTTON_LEFT, .x = wx, .y = wy } };
	ui_rect(90, 100, 220, 40, 0);
	sdl_present();
	sdl_input(&click);
	click.type = SDL_EVENT_MOUSE_BUTTON_UP;
	click.button.down = false;
	sdl_input(&click);
	SDL_Event letter = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                           .scancode = SDL_SCANCODE_W } };
	sdl_input(&letter);
	letter.type = SDL_EVENT_KEY_UP;
	letter.key.down = false;
	sdl_input(&letter);
	assert(sdl_probe_pending());
	ui_rect(100, 200, 300, 10, 0xffffff); /* unrelated grid update */
	ui_rect(90, 100, 220, 40, 0); /* identical field repaint */
	ui_rect(200, 114, 2, 12, 0xffffff); /* caret */
	sdl_present();
	assert(sdl_probe_pending());
	ui_rect(200, 114, 8, 12, 0xffffff);
	ui_rect(200, 114, 8, 12, 0); /* restored before presentation */
	sdl_present();
	assert(sdl_probe_pending());
	ui_rect(200, 114, 8, 12, 0xffffff);
	sdl_present();
	assert(!sdl_probe_pending());
	sdl_probe_key();
	assert(!sdl_probe_pending());
	sdl_probe_click((SDL_Point){ desktop->w - 1, desktop->h - 1 });
	sdl_probe_key();
	assert(sdl_probe_pending());
	sdl_input(&(SDL_Event){ .type = SDL_EVENT_WINDOW_FOCUS_LOST });
	assert(!sdl_probe_pending());
	delayed_probe_test();
	SDL_ResetHint("RDESKTOP_TEXT_LATENCY");
	puts("SDL text probe PASS");
}

extern RD_BOOL g_pending_resize_defer, g_pending_resize;
static bool available;
static unsigned layouts;
static uint32 sent_w, sent_h;

RD_BOOL __wrap_dvc_channels_is_available(const char *name)
{
	assert(!strcmp(name, "Microsoft::Windows::RDS::DisplayControl"));
	return available;
}
void __wrap_dvc_send(const char *name, STREAM s)
{
	/* Decode the actual single-monitor DISPLAYCONTROL_MONITOR_LAYOUT_PDU
	 * just before it would be written into the dynamic virtual channel. */
	assert(!strcmp(name, "Microsoft::Windows::RDS::DisplayControl"));
	assert(s_length(s) == 56);
	uint32 fields[14];
	for (int i = 0; i < 14; i++)
	{
		uint8 *p = s->data + 4*i;
		fields[i] = p[0] | p[1]<<8 | p[2]<<16 | (uint32)p[3]<<24;
	}
	assert(fields[0] == 2 && fields[1] == 56 && fields[2] == 40 && fields[3] == 1);
	assert(fields[4] == 1 && fields[5] == 0 && fields[6] == 0);
	assert(fields[12] == 100 && fields[13] == 100);
	sent_w = fields[7];
	sent_h = fields[8];
	layouts++;
}

static void resize_test(void)
{
	int w, h;
	SDL_GetWindowSize(window, &w, &h);
	assert(SDL_SetWindowSize(window, w + 62, h + 40));
	SDL_SyncWindow(window);
	SDL_PumpEvents();
	SDL_GetRenderOutputSize(renderer, &w, &h);
	sdl_size_changed(1000);
	sdl_size_changed(1100);
	sdl_resize_tick(1450);
	assert(!layouts && !g_pending_resize);
	available = true;
	sdl_resize_tick(1451);
	assert(!layouts);
	g_pending_resize_defer = False;
	g_view_width = 320;
	sdl_size_changed(1500);
	sdl_resize_tick(1750);
	assert(!layouts);
	g_view_width = 0;
	sdl_size_changed(1500);
	sdl_resize_tick(1699);
	assert(!layouts);
	sdl_resize_tick(1700);
	assert(layouts == 1 && sent_w == (uint32)(w & ~1) && sent_h == (uint32)h);
	printf("RDPEDISP %ux%u for output %dx%d\n", sent_w, sent_h,w,h);
	ui_resize_window(sent_w, sent_h);
	sdl_size_changed(1800);
	sdl_resize_tick(2100);
	assert(layouts == 1 && !g_pending_resize && !g_exit_mainloop);
}

static uint64 uploaded;
bool __real_SDL_UpdateTexture(SDL_Texture *, const SDL_Rect *, const void *, int);
bool __wrap_SDL_UpdateTexture(SDL_Texture *t, const SDL_Rect *r, const void *src, int pitch)
{
	uploaded += (uint64)r->w * r->h * 4;
	return __real_SDL_UpdateTexture(t, r, src, pitch);
}

static bool capture;
static SDL_Surface *frame;
static unsigned requests, announcements;
static uint8 reply[128];
static size_t reply_len;

bool __real_SDL_RenderPresent(SDL_Renderer *renderer);
bool __wrap_SDL_RenderPresent(SDL_Renderer *r)
{
	if (capture)
	{
		if (frame)
			SDL_DestroySurface(frame);
		frame = SDL_RenderReadPixels(r, NULL);
		assert(frame);
	}
	return __real_SDL_RenderPresent(r);
}

void __wrap_cliprdr_send_simple_native_format_announce(uint32 id)
{
	assert(id == CF_UNICODETEXT);
	announcements++;
}
void __wrap_cliprdr_send_native_format_announce(uint8 *data, uint32 len)
{
	(void)data;
	assert(len == 0);
}
void __wrap_cliprdr_send_data_request(uint32 id)
{
	assert(id == CF_UNICODETEXT);
	requests++;
}
void __wrap_cliprdr_send_data(uint8 *data, uint32 len)
{
	assert(len <= sizeof(reply));
	if (len)
		memcpy(reply, data, len);
	reply_len = len;
}

static void clipboard(void)
{
	uint8 fmt[36] = { CF_UNICODETEXT };
	uint8 wire[] = { 0x2f,4,13,0,10,0,0x3d,0xd8,0x00,0xde,0,0 };
	assert(SDL_SetClipboardText("Я\n😀"));
	ui_clip_sync();
	assert(announcements == 1);
	ui_clip_request_data(CF_UNICODETEXT);
	assert(reply_len == sizeof(wire) && !memcmp(reply, wire, reply_len));
	assert(SDL_SetClipboardText("other"));
	ui_clip_format_announce(fmt, 36);
	ui_clip_format_announce(fmt, 36);
	assert(requests == 1);
	ui_clip_handle_data(wire, sizeof(wire));
	assert(requests == 2);
	char *text = SDL_GetClipboardText();
	assert(!strcmp(text, "other"));
	SDL_free(text);
	ui_clip_handle_data(wire, sizeof(wire));
	text = SDL_GetClipboardText();
	assert(!strcmp(text, "Я\n😀"));
	SDL_free(text);
	ui_clip_format_announce(fmt, 36);
	assert(SDL_SetClipboardText("local"));
	sdl_clip_changed();
	ui_clip_handle_data(wire, sizeof(wire));
	text = SDL_GetClipboardText();
	assert(!strcmp(text, "local"));
	SDL_free(text);
}

static void compressed_updates(void)
{
	/* A match in a second PDU refers to the first PDU's history. */
	for (int big = 0; big <= 1; ++big)
	{
		uint8 data[] = { 'A','B','C', big ? 0xf8 : 0xf0, big ? 0x60 : 0xc0 };
		struct stream src = { .data = data, .p = data, .end = data + sizeof(data) }, view;
		uint8 flags = RDP_MPPC_COMPRESSED | (big ? RDP_MPPC_BIG : 0);
		assert(mppc_expand_stream(&src, 3, flags | RDP_MPPC_FLUSH, &view));
		assert(s_remaining(&view) == 3 && !memcmp(view.p, "ABC", 3));
		assert(mppc_expand_stream(&src, 2, flags, &view));
		assert(s_check_end(&src) && s_remaining(&view) == 3 && !memcmp(view.p, "ABC", 3));
	}

	/* All compressed bytes here are 7-bit literals. The plain bitmap
	 * immediately after them deliberately contains high-bit bytes. */
	uint8 packet[] = {
		FASTPATH_UPDATETYPE_BITMAP | FASTPATH_FRAGMENT_FIRST | FASTPATH_OUTPUT_COMPRESSION_USED,
		RDP_MPPC_COMPRESSED | RDP_MPPC_FLUSH, 22,0,
		1,0, 1,0, 8,0, 8,0, 11,0, 8,0, 4,0, 1,0, 24,0, 0,0, 12,0,
		FASTPATH_UPDATETYPE_BITMAP | FASTPATH_FRAGMENT_LAST | FASTPATH_OUTPUT_COMPRESSION_USED,
		RDP_MPPC_COMPRESSED | RDP_MPPC_FLUSH, 12,0,
		1,2,3, 4,5,6, 7,8,9, 10,11,12,
		FASTPATH_UPDATETYPE_BITMAP, 34,0,
		1,0, 1,0, 8,0, 9,0, 11,0, 9,0, 4,0, 1,0, 24,0, 0,0, 12,0,
		255,254,253, 4,5,6, 7,8,9, 10,11,12
	};
	struct stream s = { .data = packet, .p = packet, .end = packet + sizeof(packet) };
	process_ts_fp_updates(&s);
	assert(s_check_end(&s));
	Uint32 *pixels = desktop->pixels;
	assert((pixels[8*desktop->pitch/4+8] & 0xffffff) == 0x030201);
	assert((pixels[9*desktop->pitch/4+8] & 0xffffff) == 0xfdfeff);
	puts("MPPC history, fragments and mixed Fast-Path updates PASS");
}

static void padded_rows(void)
{
	/* A pair of one-pixel BGR24 scanlines with distinct padding. */
	uint8 rows[] = {
		1,0, 0,0, 0,0, 0,0, 1,0, 1,0, 2,0, 24,0, 0,0, 8,0,
		1,2,3,255, 4,5,6,255
	};
	struct stream s = { .data = rows, .p = rows, .end = rows + sizeof(rows) };
	process_bitmap_updates(&s);
	assert(s_check_end(&s));
	Uint32 *pixels = desktop->pixels;
	assert((pixels[0] & 0xffffff) == 0x060504);
	assert((pixels[desktop->pitch / 4] & 0xffffff) == 0x030201);
}

static void bitmap_spans(void)
{
	/* A literal run crosses a row boundary, followed by a copy from
	 * the previous row. The last two pixels remain unwritten. */
	for (int b = 1; b <= 3; ++b)
	{
		uint8 src[2 + 7*3] = { 0x87 };
		uint16 aligned[5*3*2];
		uint8 *dst = (uint8 *) aligned;
		memset(dst, 0x55, sizeof(aligned));
		for (int n = 0; n < 7*b; ++n)
			src[n+1] = n+1;
		src[7*b+1] = 6;
		assert(bitmap_decompress(dst, 5, 3, src, 2+7*b, b));
		assert(!memcmp(dst+10*b, src+1, 5*b));
		assert(!memcmp(dst+5*b, src+1+5*b, 2*b));
		assert(!memcmp(dst+7*b, src+1+2*b, 3*b));
		assert(!memcmp(dst, dst+5*b, 3*b));
		for (int n = 3*b; n < 5*b; ++n)
			assert(!dst[n]);
		assert(!bitmap_decompress(dst, 5, 3, src, 7*b, b));
	}

	/* Compare every channel with SDL, including unaligned starts, the
	 * scalar tail, source padding and clipping against the desktop. */
	assert(g_server_depth == 24);
	for (int w = 1; w <= 67; ++w)
	{
		int stride = (w+2)*3;
		uint8 raw[1+69*3*3];
		uint8 *src = raw+1;
		Uint32 expected[67*3];
		for (int i = 0; i < 3*stride; ++i)
			src[i] = (i*37 + w*61) & 255;
		assert(SDL_ConvertPixels(w, 3, SDL_PIXELFORMAT_BGR24, src, stride,
		                         desktop->format, expected, w*4));
		for (int flip = 0; flip < 2; ++flip)
		{
			int x = desktop->w - w;
			if (flip)
				sdl_paint_bottom_up(x, 0, w+1, 2, w+2, 3, src);
			else
				ui_paint_bitmap(x, 0, w+1, 2, w+2, 3, src);
			for (int y = 0; y < 2; ++y)
			{
				Uint32 *row = (Uint32 *)desktop->pixels + y*desktop->pitch/4 + x;
				for (int i = 0; i < w; ++i)
					assert(!((row[i] ^ expected[(flip ? 2-y : y)*w+i]) & 0xffffff));
			}
		}
	}
	puts("RLE spans and BGR24 conversion PASS");
}

static void bitmap(void)
{
	/* A Fast-Path 4x2 BGR24 bottom-up bitmap containing alternating
	 * one-pixel lines. Use the actual PDU reader, not just SDL calls. */
	uint8 packet[] = {
		FASTPATH_UPDATETYPE_BITMAP, 46,0, 1,0, 1,0,
		2,0, 3,0, 5,0, 4,0, 4,0, 2,0, 24,0, 0,0, 24,0,
		255,0,0, 0,0,255, 255,0,0, 0,0,255,
		0,0,255, 255,0,0, 0,0,255, 255,0,0
	};
	STREAM s = s_alloc(sizeof(packet));
	out_uint8a(s, packet, sizeof(packet));
	s_mark_end(s);
	s_seek(s, 0);
	process_ts_fp_updates(s);
	s_free(s);
	sdl_present();
	SDL_Point o = sdl_origin();
	for (int y = 0; y < 2; ++y)
		for (int x = 0; x < 4; ++x)
		{
			Uint8 r, g, b, a;
			int px = o.x + 2 + x, py = o.y + 3 + y;
			assert(SDL_ReadSurfacePixel(frame, px, py, &r, &g, &b, &a));
			assert(!g && r == ((x+y)%2 ? 0 : 255) && b == 255-r);
			float wx, wy;
			SDL_Point p;
			assert(SDL_RenderCoordinatesToWindow(renderer, px + .5f, py + .5f, &wx, &wy));
			assert(sdl_map_pointer(wx, wy, &p) && p.x == x + 2 && p.y == y + 3);
		}
}

int main(int argc, char **argv)
{
	bool allow_screensaver = SDL_GetHintBoolean(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, true);

	assert(ui_init());
	assert(ui_create_window(640, 480));
	SDL_SyncWindow(window);
	SDL_PumpEvents();
	assert(SDL_ScreenSaverEnabled() == allow_screensaver);
	int w,h,pw,ph;
	SDL_GetWindowSize(window, &w, &h);
	SDL_GetRenderOutputSize(renderer, &pw, &ph);
	printf("%s %s window=%dx%d output=%dx%d density=%.3f\n", SDL_GetCurrentVideoDriver(),
	       SDL_GetRendererName(renderer), w,h,pw,ph,SDL_GetWindowPixelDensity(window));
	fflush(stdout);
	if (getenv("EXPECT_SCALE"))
		assert(SDL_fabsf(SDL_GetWindowPixelDensity(window) - atof(getenv("EXPECT_SCALE"))) < .01f);
	assert(pw >= 640 && pw <= 642 && ph >= 480 && ph <= 482);
	if (getenv("TEST_PRIVATE_X11"))
		x11_input_test();
	input_test();
	text_probe_test();
	capture = true;
	bitmap();
	uploaded = 0;
	bitmap();
	assert(uploaded == 4*2*4);
	sdl_expose();
	sdl_present();
	assert(uploaded == 4*2*4); /* repaint reuses texture */
	uploaded = 0;
	for (int i = 0; i < 100; ++i)
		ui_rect(20 + i%10 * 16, 20 + i/10 * 8, 4, 2, 0xff00);
	sdl_present();
	assert(uploaded > 0 && uploaded <= 160 * 80 * 4);
	SDL_Point origin = sdl_origin();
	for (int i = 0; i < 100; ++i)
	{
		Uint8 r, g, b, a;
		assert(SDL_ReadSurfacePixel(frame, origin.x + 20 + i%10 * 16,
		                            origin.y + 20 + i/10 * 8, &r, &g, &b, &a));
		assert(!r && g == 255 && !b);
	}
	printf("100 grid cells: %llu bytes uploaded\n", (unsigned long long) uploaded);
	ui_resize_window(320, 240);
	bitmap();
	ui_screenblt(ROP2_COPY, 3, 3, 4, 2, 2, 3);
	ui_set_clip(3, 3, 1, 1);
	ui_rect(2, 3, 6, 1, 0xff00);
	ui_reset_clip();
	Uint32 *pixels = (Uint32 *)desktop->pixels + 3 * desktop->pitch / 4;
	assert((pixels[2]&0xffffff) == 0xff0000 && (pixels[3]&0xffffff) == 0xff00 &&
	       (pixels[4]&0xffffff) == 0xff && (pixels[5]&0xffffff) == 0xff0000);
	ui_resize_window(pw+80, ph+60);
	sdl_pan(500, 500);
	assert(sdl_origin().x == -80 && sdl_origin().y == -60);
	SDL_Point point;
	assert(sdl_map_pointer(0, 0, &point) && point.x == 80 && point.y == 60);
	sdl_pan(-500, -500);
	bitmap();
	resize_test();
	bitmap();
	sdl_recreate_texture();
	sdl_present();
	if (!strcmp(SDL_GetCurrentVideoDriver(), "dummy") || getenv("TEST_PRIVATE_CLIPBOARD"))
		clipboard();
	padded_rows();
	bitmap_spans();
	compressed_updates();
	if (argc > 1)
	{
		assert(argc % 2 == 1);
		g_server_depth = 16;
		for (int i = 1; i < argc; i+=2)
		{
			uint8 input[16384], decoded[8192], expected[8192];
			FILE *compressed = fopen(argv[i], "rb");
			FILE *reference = fopen(argv[i+1], "rb");
			assert(compressed && reference);
			int n = fread(input, 1, sizeof(input), compressed);
			assert(n && feof(compressed));
			assert(fread(expected, 1, sizeof(expected), reference) == sizeof(expected));
			fclose(compressed);
			fclose(reference);
			memset(decoded, 0xa5, sizeof(decoded));
			assert(bitmap_decompress(decoded, 64, 64, input, n, 2));
			/* rdesktop normalizes bottom-up RLE tiles to top-down. */
			for (int y = 0; y < 64; ++y)
				assert(!memcmp(decoded + y*128, expected + (63-y)*128, 128));
			ui_paint_bitmap(0, 0, 64, 64, 64, 64, decoded);
			sdl_present();
		}
		printf("%d RLE tiles matched\n", argc/2);
	}
	SDL_DestroySurface(frame);
	ui_destroy_window();
	ui_deinit();
	puts("PASS");
	return 0;
}
