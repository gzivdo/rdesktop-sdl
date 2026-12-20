/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test the RDPSND channel and a real private PipeWire server. */
#include <assert.h>
#include <unistd.h>
#include "rdesktop.h"
#include "rdpsnd.h"
#include "rdpsnd_dsp.h"

extern RD_BOOL g_rdpsnd;
extern struct audio_driver *current_driver;
static VCHANNEL channel;
static unsigned confirms, count;

VCHANNEL *__wrap_channel_register(char *name, uint32 flags, void (*callback)(STREAM))
{
	UNUSED(flags);
	if (!strcmp(name, "rdpsnd"))
		channel.process = callback;
	return &channel;
}

STREAM __wrap_channel_init(VCHANNEL *c, uint32 length)
{
	assert(c == &channel);
	return s_alloc(length);
}

void __wrap_channel_send(STREAM s, VCHANNEL *c)
{
	assert(c == &channel);
	if (s->data[0] == 7)
	{
		assert(s_length(s) >= 24);
		count = s->data[18] | (s->data[19] << 8);
		assert((s->data[4] & TSSNDCAPS_ALIVE) == (count ? TSSNDCAPS_ALIVE : 0));
	}
	else
	{
		assert(s->data[0] == 5 && s_length(s) == 8);
		assert(s->data[6] == confirms);
		++confirms;
	}
}

static void send_data(uint8 *data, size_t size)
{
	struct stream s = { .data = data, .p = data, .end = data + size };
	channel.process(&s);
	assert(s_check_end(&s));
}

static void negotiate(void)
{
	uint8 request[] = {
		7,0, 56,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0, 2,0, 0,2,0,0,
		1,0, 2,0, 0x80,0xbb,0,0, 0,0xee,2,0, 4,0, 16,0, 0,0,
		1,0, 1,0, 0x40,0x1f,0,0, 0x40,0x1f,0,0, 1,0, 8,0, 0,0
	};
	count = 99;
	send_data(request, sizeof(request));
}

static void wave(int index, int mono)
{
	/* A 10 ms SNDC_WAVE, split at the padding in the second message. */
	int bytes = mono ? 80 : 1920;
	uint8 msg[1920+16] = { 2,0, (bytes+8)&255,(bytes+8)>>8,
		index*10,0, mono,0, index,0,0,0 };
	for (int i = 0; i < bytes; ++i)
	{
		int frame = mono ? i : i/4;
		int period = mono ? 8 : (i%4 < 2 ? 48 : 24);
		int level = (frame % period < period/2) ? 1 : -1;
		msg[12+i+(i>=4 ? 4 : 0)] = mono ? 128 + level*32 : (i%2 ? level*32 : 0);
	}
	send_data(msg, 16);
	send_data(msg+16, bytes);
}

static void poll_sound(void)
{
	fd_set r, w;
	FD_ZERO(&r);
	FD_ZERO(&w);
	int n = -1;
	struct timeval tv = { 0, 100000 };
	rdpsnd_add_fds(&n, &r, &w, &tv);
	assert(select(n+1, &r, &w, NULL, &tv) >= 0);
	rdpsnd_check_fds(&r, &w);
}

static void volume(void)
{
	RD_WAVEFORMATEX f = { .wFormatTag = WAVE_FORMAT_PCM, .nChannels = 1, .wBitsPerSample = 8 };
	uint8 pcm[] = { 0, 128, 255, 17 };
	rdpsnd_dsp_softvol_set(0, 0);
	rdpsnd_dsp_softvol(pcm, 3, &f);
	assert(pcm[0] == 128 && pcm[1] == 128 && pcm[2] == 128 && pcm[3] == 17);
	rdpsnd_dsp_softvol_set(65535, 65535);
}

int main(int argc, char **argv)
{
	alarm(12);
	volume();
	assert(argc >= 2);
	g_rdpsnd = True;
	char driver[] = "pipewire:rdp-test-sink";
	assert(rdpsnd_init(!strcmp(argv[1], "auto") ? NULL : driver));
	negotiate();
	if (!strcmp(argv[1], "missing"))
	{
		assert(count == 0);
		puts("PipeWire unavailable PASS");
		return 0;
	}
	assert(count == 2 && current_driver && !strcmp(current_driver->name, "pipewire"));
	if (!strcmp(argv[1], "loss"))
	{
		wave(0, 0);
		while (!confirms)
			poll_sound();
		/* Queue a second burst while the harness terminates its server. */
		for (int i = 1; i < 32; ++i)
			wave(i, 0);
		puts("ready");
		fflush(stdout);
		while (confirms < 32)
			poll_sound();
		rdpsnd_reset_state();
		puts("PipeWire daemon loss PASS");
		return 0;
	}
	uint8 stop[] = { 1,0,0,0 }, balance[] = { 3,0,4,0,255,255,0,0 };
	for (int pass = 0; pass < 3; ++pass)
	{
		for (int i = 0; i < 80; ++i)
		{
			if (i == 40 && pass == 0)
				send_data(balance, sizeof(balance));
			while (pass*80 + (unsigned)i >= confirms + 10)
				poll_sound();
			wave(pass*80+i, pass == 1);
		}
		send_data(stop, sizeof(stop));
		while (confirms != (unsigned)(pass+1)*80)
			poll_sound();
		balance[6] = balance[7] = 255;
		send_data(balance, sizeof(balance));
	}
	wave(240, 0);
	rdpsnd_reset_state();
	puts("PipeWire PCM stereo, mono, close and 240 confirmations PASS");
	return 0;
}
