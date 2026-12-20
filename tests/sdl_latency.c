/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Isolated socketpair. Use the real transport without opening a listening
 * socket or changing certificate handling in the client. */
#include "../tcp.c"
#include "sdl/ui.h"

enum { CELLS = 100, GAP_MS = 120 };
static uint8 cell[] = {
	FASTPATH_UPDATETYPE_BITMAP, 46,0, 1,0, 1,0,
	2,0, 3,0, 5,0, 4,0, 4,0, 2,0, 24,0, 0,0, 24,0,
	255,0,0, 0,0,255, 255,0,0, 0,0,255,
	0,0,255, 255,0,0, 0,0,255, 255,0,0
};
static uint8 encrypted[16384];
static size_t used;
static Uint64 key_at, click_at;
static const char priority[] = "NORMAL:-VERS-ALL:+VERS-TLS1.2:-KX-ALL:+ANON-ECDH";

static ssize_t capture(gnutls_transport_ptr_t fd, const void *buf, size_t len)
{
	(void)fd;
	assert(used + len <= sizeof(encrypted));
	memcpy(encrypted + used, buf, len);
	used += len;
	return len;
}

static Uint64 inject(void)
{
	SDL_Event key = { .key = { .type = SDL_EVENT_KEY_DOWN, .down = true,
	                           .scancode = SDL_SCANCODE_A } };
	SDL_Event click = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN, .down = true,
	                                .button = SDL_BUTTON_LEFT, .x = 100, .y = 100 } };
	Uint64 start = SDL_GetTicksNS();
	assert(SDL_PushEvent(&key) && SDL_PushEvent(&click));
	key.type = SDL_EVENT_KEY_UP;
	key.key.down = false;
	click.type = SDL_EVENT_MOUSE_BUTTON_UP;
	click.button.down = false;
	assert(SDL_PushEvent(&key) && SDL_PushEvent(&click));
	return start;
}

void __wrap_rdp_send_input(uint32 time, uint16 type, uint16 flags, uint16 p1, uint16 p2)
{
	(void)time;
	(void)p1;
	(void)p2;
	if ((type == RDP_INPUT_SCANCODE && !(flags & KBD_FLAG_UP)) ||
	    (type == RDP_INPUT_MOUSE && (flags & MOUSE_FLAG_DOWN)))
	{
		/* Send a one-byte marker through the same full-duplex TLS session. */
		STREAM s = tcp_init(1);
		out_uint8(s, (uint8) type);
		s_mark_end(s);
		tcp_send(s);
		s_free(s);
		assert(!g_network_error);
		if (type == RDP_INPUT_SCANCODE)
			key_at = SDL_GetTicksNS();
		else
			click_at = SDL_GetTicksNS();
	}
}

struct peer {
	int fd;
	Uint64 start;
	gnutls_session_t tls;
	gnutls_anon_server_credentials_t credentials;
};

static int SDLCALL peer_main(void *arg)
{
	struct peer *peer = arg;
	gnutls_session_t tls;
	gnutls_anon_server_credentials_t credentials;
	assert(!gnutls_anon_allocate_server_credentials(&credentials));
	assert(!gnutls_init(&tls, GNUTLS_SERVER));
	assert(!gnutls_priority_set_direct(tls, priority, NULL));
	assert(!gnutls_credentials_set(tls, GNUTLS_CRD_ANON, credentials));
	gnutls_transport_set_int(tls, peer->fd);
	assert(!gnutls_handshake(tls));
	gnutls_transport_set_push_function(tls, capture);
	uint8 data[1 + CELLS * sizeof(cell)] = { 42 };
	for (int i = 0; i < CELLS; ++i)
	{
		uint8 *p = data + 1 + i * sizeof(cell);
		memcpy(p, cell, sizeof(cell));
		p[7] = 2 + i%10 * 16;
		p[11] = p[7] + 3;
		p[9] = 3 + i/10 * 8;
		p[13] = p[9] + 1;
	}
	assert(gnutls_record_send(tls, data, sizeof(data)) == sizeof(data));
	assert(used > 6 && write(peer->fd, encrypted, 6) == 6);
	SDL_Delay(20);
	peer->start = inject();
	SDL_Delay(GAP_MS);
	assert(write(peer->fd, encrypted+6, used-6) == (ssize_t)used-6);
	peer->tls = tls;
	peer->credentials = credentials;
	return 0;
}

static double measure(const char *label, Uint64 start)
{
	SDL_Event e;
	while (SDL_PollEvent(&e))
		sdl_input(&e);
	assert(key_at >= start && click_at >= start);
	double key_ms = (key_at - start) / 1e6, click_ms = (click_at - start) / 1e6;
	printf("%s: key %.2f ms, mouse %.2f ms\n", label, key_ms, click_ms);
	fflush(stdout);
	return MAX(key_ms, click_ms);
}

static int SDLCALL delayed_field(void *arg)
{
	struct peer *peer = arg;
	uint8 update[sizeof(cell)];
	memcpy(update, cell, sizeof(cell));
	for (int i = 0; i < 2; ++i)
	{
		/* First change a different row. Delay the field past the old
		 * timeout while the client is waiting for network input. */
		SDL_Delay(i ? 2050 : 100);
		update[7] = 200;
		update[11] = 203;
		update[9] = i ? 120 : 180;
		update[13] = update[9] + 1;
		used = 0;
		assert(gnutls_record_send(peer->tls, update, sizeof(update)) == sizeof(update));
		assert(write(peer->fd, encrypted, used) == (ssize_t)used);
	}
	return 0;
}

/* Split the first header across records, then coalesce its body with
 * another header. The second body also grows the shared input stream. */
static void packet_boundaries(struct peer *peer)
{
	uint8 data[6 + 5000] = { 0,6, 12,13,14,15, 3,0, 0x13,0x88, 2,ISO_PDU_DT,0x80 };
	data[sizeof(data)-1] = 77;
	used = 0;
	assert(gnutls_record_send(peer->tls, data, 3) == 3);
	assert(gnutls_record_send(peer->tls, data+3, 10) == 10);
	assert(gnutls_record_send(peer->tls, data+13, sizeof(data)-13) == (ssize_t)sizeof(data)-13);
	assert(write(peer->fd, encrypted, used) == (ssize_t)used);
	RD_BOOL fast;
	uint8 header;
	STREAM s = iso_recv(&fast, &header);
	assert(s && fast && s_tell(s) == 2 && s_remaining(s) == 4 && !memcmp(s->p, data+2, 4));
	s = iso_recv(&fast, &header);
	assert(s && !fast && s_tell(s) == 7 && s_remaining(s) == 4993 && !memcmp(s->p, data+13, 4993));
	puts("TLS and ISO packet boundaries PASS");
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	alarm(10);
	assert(ui_init() && ui_create_window(640, 480));
	SDL_SyncWindow(window);
	int pair[2];
	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
	g_sock = pair[0];
	struct peer peer = { .fd = pair[1] };
	gnutls_anon_client_credentials_t credentials;
	assert(!gnutls_global_init());
	assert(!gnutls_anon_allocate_client_credentials(&credentials));
	assert(!gnutls_init(&g_tls_session, GNUTLS_CLIENT));
	assert(!gnutls_priority_set_direct(g_tls_session, priority, NULL));
	assert(!gnutls_credentials_set(g_tls_session, GNUTLS_CRD_ANON, credentials));
	gnutls_transport_set_int(g_tls_session, g_sock);
	SDL_Thread *thread = SDL_CreateThread(peer_main, "peer", &peer);
	assert(thread && !gnutls_handshake(g_tls_session));
	g_ssl_initialized = True;
	tcp_run_ui(True);
	STREAM s = tcp_recv(NULL, 1);
	assert(s && s->data[0] == 42);
	SDL_WaitThread(thread, NULL);
	double split = measure("split TLS record", peer.start);
	Uint64 start = 0;
	for (int i = 0; i < CELLS; ++i)
	{
		if (i == 1)
			start = inject();
		assert(gnutls_record_check_pending(g_tls_session) >= sizeof(cell));
		s = tcp_recv(NULL, sizeof(cell));
		assert(s);
		process_ts_fp_updates(s);
		SDL_Delay(1); /* artificial per-cell work, independent of CPU speed */
	}
	double burst = measure("buffered grid", start);
	for (int i = 0; i < 2; i++)
	{
		uint8 marker;
		assert(gnutls_record_recv(peer.tls, &marker, 1) == 1 && marker == RDP_INPUT_SCANCODE);
		assert(gnutls_record_recv(peer.tls, &marker, 1) == 1 && marker == (uint8) RDP_INPUT_MOUSE);
	}
	assert(SDL_SetHintWithPriority("RDESKTOP_TEXT_LATENCY", "1", SDL_HINT_OVERRIDE));
	assert(SDL_SetHintWithPriority("RDESKTOP_TEXT_REFRESH", "0", SDL_HINT_OVERRIDE));
	ui_rect(200, 120, 4, 2, 0);
	sdl_present();
	sdl_probe_click((SDL_Point){ 200, 120 });
	sdl_probe_key();
	thread = SDL_CreateThread(delayed_field, "delayed-field", &peer);
	assert(thread);
	for (int i = 0; i < 2; ++i)
	{
		s = tcp_recv(NULL, sizeof(cell));
		assert(s && sdl_probe_pending());
		process_ts_fp_updates(s);
		sdl_present();
		assert(sdl_probe_pending() == (i == 0));
	}
	SDL_WaitThread(thread, NULL);
	puts("Delayed field over TLS PASS");
	packet_boundaries(&peer);
	gnutls_deinit(peer.tls);
	gnutls_anon_free_server_credentials(peer.credentials);
	sdl_present();
	tcp_run_ui(False);
	gnutls_deinit(g_tls_session);
	gnutls_anon_free_client_credentials(credentials);
	gnutls_global_deinit();
	close(pair[0]);
	close(pair[1]);
	xfree(g_in.data);
	ui_destroy_window();
	ui_deinit();
	assert(split < 60 && burst < 60);
	return 0;
}
