/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <iconv.h>
#include "rdesktop.h"
#include "ui.h"

#define MAX_TEXT (16U * 1024 * 1024)

/* Only one CLIPRDR data request can be outstanding: responses have no ID.
 * A local copy or newer remote announcement supersedes an in-flight reply. */
static bool ready, local, pending, stale, queued;

void sdl_clip_reset(void)
{
	ready = local = pending = stale = queued = false;
}

static void request(void)
{
	pending = true;
	stale = queued = false;
	cliprdr_send_data_request(CF_UNICODETEXT);
}

void ui_clip_set_mode(const char *mode)
{
	g_rdpclip = !strcmp(mode, "CLIPBOARD") || !strcmp(mode, "PRIMARYCLIPBOARD");
}

void sdl_clip_changed(void)
{
	if (!ready)
		return;
	stale = pending;
	queued = false;
	local = SDL_HasClipboardText();
	if (local)
		cliprdr_send_simple_native_format_announce(CF_UNICODETEXT);
	else
	{
		uint8 empty = 0;
		cliprdr_send_native_format_announce(&empty, 0);
	}
}

void ui_clip_sync(void)
{
	sdl_clip_reset();
	ready = true;
	sdl_clip_changed();
}

void ui_clip_format_announce(uint8 *data, uint32 length)
{
	local = queued = false;
	stale = pending;
	/* rdesktop negotiates fixed length 36-byte format records. */
	for (; length >= 36; data += 36, length -= 36)
	{
		if (data[0] == CF_UNICODETEXT && !data[1] && !data[2] && !data[3])
		{
			if (pending)
				queued = true;
			else
				request();
			break;
		}
	}
}

void ui_clip_request_failed(void)
{
	pending = false;
	if (queued)
		request();
}

static char *recode(const char *to, const char *from, char *src, size_t size, size_t *written)
{
	iconv_t cd = iconv_open(to, from);
	if (cd == (iconv_t) -1)
		return NULL;
	size_t capacity = size * 2 + 2, left = capacity;
	char *buffer = xmalloc(capacity);
	char *out = buffer;
	size_t result = iconv(cd, &src, &size, &out, &left);
	iconv_close(cd);
	if (result == (size_t) -1)
	{
		xfree(buffer);
		return NULL;
	}
	*written = capacity - left;
	return buffer;
}

void ui_clip_handle_data(uint8 *data, uint32 length)
{
	if (!pending)
		return;
	if (!stale && length && !(length & 1) && length <= MAX_TEXT)
	{
		size_t n;
		char *text = recode("UTF-8", "UTF-16LE", (char *)data, length, &n);
		if (text)
		{
			size_t j = 0;
			for (size_t i = 0; i < n && text[i]; i++)
				if (text[i] != '\r' || i + 1 == n || text[i+1] != '\n')
					text[j++] = text[i];
			text[j] = 0;
			if (!SDL_SetClipboardText(text))
				logger(Clipboard, Warning, "SDL clipboard: %s", SDL_GetError());
			xfree(text);
		}
	}
	ui_clip_request_failed();
}

void ui_clip_request_data(uint32 format)
{
	char *text = local && format == CF_UNICODETEXT ? SDL_GetClipboardText() : NULL;
	size_t size = text ? strlen(text) : 0;
	size_t written = 0;
	char *wire = NULL;
	if (text && size <= MAX_TEXT)
	{
		char *crlf = xmalloc(size * 2 + 1);
		size_t j = 0;
		for (size_t i = 0; i < size; i++)
		{
			if (text[i] == '\n' && (!i || text[i-1] != '\r'))
				crlf[j++] = '\r';
			crlf[j++] = text[i];
		}
		crlf[j++] = 0;
		wire = recode("UTF-16LE", "UTF-8", crlf, j, &written);
		xfree(crlf);
	}
	SDL_free(text);
	if (wire && written <= MAX_TEXT)
		cliprdr_send_data((uint8 *) wire, written);
	else
		cliprdr_send_data(NULL, 0);
	if (wire)
		xfree(wire);
}
