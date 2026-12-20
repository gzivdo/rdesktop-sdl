/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native PipeWire playback for RDPSND. */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include "rdesktop.h"
#include "rdpsnd.h"
#include "rdpsnd_dsp.h"

static struct pw_thread_loop *loop;
static struct pw_context *context;
static struct pw_core *core;
static struct pw_stream *stream;
static struct spa_hook listener;
static const char *target;
static int notify_fd = -1;
static RD_BOOL running;
static unsigned rate, stride;
static uint8 silence;

/* The RDP queue owns the PCM. Publish only references, in the same order.
 * Only the RDP thread retires packets and sends confirmations. The RT
 * consumer never touches the RDP queue, allocates memory or takes locks. */
static struct piece
{
	const uint8 *pcm;
	unsigned bytes;
	uint64 finish_ns;
} pieces[RDPSND_QUEUE_SIZE];
static atomic_uint published, consumed;
static atomic_bool failed;
static unsigned retired;
static uint64 deadline;

static uint64
now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64) ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void
wake_client(void)
{
	uint64_t one = 1;
	ssize_t res = write(notify_fd, &one, sizeof(one));
	(void) res; /* Nonblocking eventfd. A full counter is already readable. */
}

static void
state_changed(void *arg, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
	UNUSED(arg);
	UNUSED(old);
	UNUSED(error);
	if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
	{
		atomic_store(&failed, true);
		wake_client();
	}
}

/* Time until the start of this buffer. Graph ticks and client PCM
 * frames may have different rates when PipeWire is resampling. */
static uint64
playback_start(void)
{
	struct pw_time t;
	uint64 now = now_ns();
	if (pw_stream_get_time_n(stream, &t, sizeof(t)) < 0)
		return now;
	uint64 delay = (t.queued + t.buffered) * 1000000000ULL / rate;
	if (t.delay > 0 && t.rate.denom)
		delay += (uint64)t.delay * t.rate.num * 1000000000ULL / t.rate.denom;
	return now + delay;
}

static void
process(void *arg)
{
	UNUSED(arg);
	struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
	if (!b)
		return;

	if (!b->buffer->n_datas || !b->buffer->datas[0].data)
	{
		pw_stream_queue_buffer(stream, b);
		return;
	}
	struct spa_data *out = &b->buffer->datas[0];
	unsigned capacity = out->maxsize / stride;
	unsigned frames = b->requested ? MIN(b->requested, capacity) : MIN(capacity, 1024u);
	unsigned size = frames * stride, offset = 0;
	unsigned head = atomic_load_explicit(&consumed, memory_order_relaxed);
	unsigned tail = atomic_load_explicit(&published, memory_order_acquire);
	unsigned pos = head;
	uint64 start = 0;

	while (pos != tail && offset < size)
	{
		struct piece *p = &pieces[pos];
		unsigned bytes = MIN(size - offset, p->bytes);
		memcpy((uint8 *)out->data + offset, p->pcm, bytes);
		offset += bytes;
		p->pcm += bytes;
		p->bytes -= bytes;
		if (p->bytes)
			break;
		if (!start)
			start = playback_start();
		p->finish_ns = start + (uint64)(offset / stride) * 1000000000ULL / rate;
		pos = (pos + 1) % RDPSND_QUEUE_SIZE;
	}
	memset((uint8 *)out->data + offset, silence, size - offset);
	out->chunk->offset = 0;
	out->chunk->stride = stride;
	out->chunk->size = size;
	b->size = frames;
	pw_stream_queue_buffer(stream, b);

	if (pos != head)
	{
		atomic_store_explicit(&consumed, pos, memory_order_release);
		wake_client();
	}
}

static const struct pw_stream_events events = {
	.version = PW_VERSION_STREAM_EVENTS,
	.state_changed = state_changed,
	.process = process
};

static void
close_out(void)
{
	if (running)
		pw_thread_loop_stop(loop);
	if (stream)
		pw_stream_destroy(stream);
	if (core)
		pw_core_disconnect(core);
	if (context)
		pw_context_destroy(context);
	if (loop)
		pw_thread_loop_destroy(loop);
	if (notify_fd >= 0)
		close(notify_fd);
	notify_fd = -1;
	running = False;
	stream = NULL;
	core = NULL;
	context = NULL;
	loop = NULL;
}

static RD_BOOL
open_out(void)
{
	static RD_BOOL initialized;
	if (!initialized)
	{
		pw_init(NULL, NULL);
		initialized = True;
	}
	loop = pw_thread_loop_new("rdesktop-audio", NULL);
	if (loop)
		context = pw_context_new(pw_thread_loop_get_loop(loop), NULL, 0);
	if (context)
		core = pw_context_connect(context, NULL, 0);
	if (core)
		return True;
	logger(Sound, Verbose, "PipeWire connection unavailable");
	close_out();
	return False;
}

static RD_BOOL
supported(RD_WAVEFORMATEX *f)
{
	return f->wFormatTag == WAVE_FORMAT_PCM &&
		(f->nChannels == 1 || f->nChannels == 2) &&
		(f->wBitsPerSample == 8 || f->wBitsPerSample == 16) &&
		f->nSamplesPerSec >= 8000 && f->nSamplesPerSec <= 192000 &&
		f->nBlockAlign == f->nChannels * (f->wBitsPerSample / 8);
}

static RD_BOOL
set_format(RD_WAVEFORMATEX *f)
{
	if (!supported(f))
		return False;
	notify_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (notify_fd < 0 || notify_fd >= FD_SETSIZE)
		return False;
	rate = f->nSamplesPerSec;
	stride = f->nBlockAlign;
	silence = f->wBitsPerSample == 8 ? 128 : 0;
	atomic_store(&published, 0);
	atomic_store(&consumed, 0);
	atomic_store(&failed, false);
	retired = 0;
	deadline = 0;

	struct pw_properties *props = pw_properties_new(
		PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
		PW_KEY_MEDIA_ROLE, "Music", PW_KEY_APP_NAME, "rdesktop",
		PW_KEY_NODE_NAME, "rdesktop.playback", PW_KEY_NODE_LATENCY, "1024/48000", NULL);
	if (!props)
		return False;
	if (target)
		pw_properties_set(props, "target.object", target);
	stream = pw_stream_new(core, "Remote Desktop", props);
	if (!stream)
		return False;
	pw_stream_add_listener(stream, &listener, &events, NULL);

	struct spa_audio_info_raw audio = {
		.format = silence ? SPA_AUDIO_FORMAT_U8 : SPA_AUDIO_FORMAT_S16_LE,
		.rate = rate, .channels = f->nChannels,
		.position = { f->nChannels == 1 ? SPA_AUDIO_CHANNEL_MONO : SPA_AUDIO_CHANNEL_FL,
			      SPA_AUDIO_CHANNEL_FR }
	};
	uint8 pod[1024];
	struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
	const struct spa_pod *params[] = {
		spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &audio)
	};
	if (!params[0] || pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
		PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
		params, 1) < 0 || pw_stream_set_active(stream, true) < 0 ||
		pw_thread_loop_start(loop) < 0)
		return False;
	running = True;
	logger(Sound, Verbose, "PipeWire playback %u Hz, %u channels, %u bits",
	       rate, f->nChannels, f->wBitsPerSample);
	return True;
}

static void
arm_timeout(void)
{
	/* A missing sink must not leave the server waiting indefinitely. */
	STREAM s = rdpsnd_queue_current_packet()->s;
	deadline = now_ns() + 2000000000ULL + s_remaining(s) / stride * 1000000000ULL / rate;
}

static void
submit(STREAM s)
{
	unsigned pos = atomic_load_explicit(&published, memory_order_relaxed);
	if (pos == retired)
		arm_timeout();
	pieces[pos].pcm = s->p;
	pieces[pos].bytes = s_remaining(s) / stride * stride;
	atomic_store_explicit(&published, (pos + 1) % RDPSND_QUEUE_SIZE, memory_order_release);
}

static void
add_fds(int *n, fd_set *rfds, fd_set *wfds, struct timeval *tv)
{
	UNUSED(wfds);
	FD_SET(notify_fd, rfds);
	*n = MAX(*n, notify_fd);
	if (deadline)
	{
		uint64 now = now_ns();
		uint64 us = deadline > now ? (deadline - now) / 1000 : 0;
		if (us < (uint64)tv->tv_sec * 1000000 + tv->tv_usec)
		{
			tv->tv_sec = us / 1000000;
			tv->tv_usec = us % 1000000;
		}
	}
}

static void
check_fds(fd_set *rfds, fd_set *wfds)
{
	UNUSED(wfds);
	if (FD_ISSET(notify_fd, rfds))
	{
		uint64_t value;
		ssize_t res = read(notify_fd, &value, sizeof(value));
		(void) res;
	}
	unsigned done = atomic_load_explicit(&consumed, memory_order_acquire);
	if (done != retired)
	{
		uint64 now = now_ns();
		while (retired != done)
		{
			uint64 end = pieces[retired].finish_ns;
			rdpsnd_queue_next(end > now ? (end - now) / 1000 : 0);
			retired = (retired + 1) % RDPSND_QUEUE_SIZE;
		}
		deadline = 0;
		if (!rdpsnd_queue_empty())
			arm_timeout();
	}
	if (atomic_load(&failed) || (deadline && now_ns() >= deadline))
	{
		logger(Sound, Warning, "PipeWire playback stopped or no output device available");
		rdpsnd_stop_playback();
	}
}

struct audio_driver *
pipewire_register(char *options)
{
	static struct audio_driver driver = {
		.name = "pipewire", .description = "Native PipeWire playback (optional target node)",
		.add_fds = add_fds, .check_fds = check_fds,
		.wave_out_open = open_out, .wave_out_close = close_out,
		.wave_out_format_supported = supported, .wave_out_set_format = set_format,
		.wave_out_volume = rdpsnd_dsp_softvol_set, .wave_out_submit = submit
	};
	target = options;
	return &driver;
}
