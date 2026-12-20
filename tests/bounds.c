/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Local regression tests for upstream reports #436 and #440. */
#include <assert.h>
#include <setjmp.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rdesktop.h"
#include "disk.h"
#include "orders.h"

extern int g_server_depth;
extern char g_codepage[];
extern DEVICE_FNS disk_fns;
extern RDPDR_DEVICE g_rdpdr_device[];

static void
test_planes(void)
{
	/* A single ARGB pixel. All four planes must be present. */
	uint8 pixel[] = { 0x10, 0x10, 4, 0x10, 3, 0x10, 2, 0x10, 1 };
	uint8 dst[4];
	assert(bitmap_decompress(dst, 1, 1, pixel, sizeof(pixel), 4));
	assert(!memcmp(dst, (uint8[]){ 1, 2, 3, 4 }, 4));
	for (int n = 0; n < (int)sizeof(pixel); n++)
		assert(!bitmap_decompress(dst, 1, 1, pixel, n, 4));
	pixel[1] = 0;
	assert(!bitmap_decompress(dst, 1, 1, pixel, sizeof(pixel), 4));
	for (int b = 1; b <= 3; b++)
	{
		uint8 colour[] = { 0x61, 1, 2, 3 };
		assert(bitmap_decompress(dst, 1, 1, colour, b + 1, b));
		assert(!bitmap_decompress(dst, 1, 1, colour, b, b));
	}
}

static void
test_streams(void)
{
	STREAM s = s_alloc(8);
	out_uint8(s, 42);
	s_mark_end(s);
	s->rdp_hdr = s->data;
	s_realloc(s, 4096);
	assert(s->p == s->end && s_tell(s) == 1 && s->data[0] == 42);
	assert(s->rdp_hdr == s->data && !s->iso_hdr && !s->channel_hdr);
	s_free(s);

	for (int big = 0; big <= 1; big++)
	{
		uint8 data[] = { 'A', 'B' };
		struct stream src = { .data = data, .p = data, .end = data + 2 }, view;
		uint8 flags = RDP_MPPC_COMPRESSED | (big ? RDP_MPPC_BIG : 0);
		/* Fill history with zero literals, leaving space for one byte. */
		int limit = big ? 65536 : 8192;
		uint8 *zeros = calloc(limit, 1);
		assert(zeros);
		struct stream fill = { .data = zeros, .p = zeros, .end = zeros + limit };
		assert(mppc_expand_stream(&fill, limit - 1, flags | RDP_MPPC_FLUSH, &view));
		free(zeros);
		assert(mppc_expand_stream(&src, 1, flags, &view) && *view.p == 'A');
		assert(!mppc_expand_stream(&src, 1, flags, &view));
	}
}

static jmp_buf rejected;

void
__wrap__rdp_protocol_error(const char *file, int line, const char *func,
			   const char *message, STREAM s)
{
	(void) file; (void) line; (void) func; (void) message; (void) s;
	longjmp(rejected, 1);
}

static void
test_cache_order(RD_BOOL v2)
{
	/* Two pixels of declared data, followed by bytes outside the order. */
	uint8 buf[32] = { 0 };
	struct stream order = { .data = buf, .p = buf, .size = sizeof(buf) };
	STREAM s = &order;
	g_server_depth = 24;
	out_uint8(s, RDP_ORDER_STANDARD | RDP_ORDER_SECONDARY);
	out_uint16_le(s, v2 ? 4 : 8);
	out_uint16_le(s, v2 ? (5 << MODE_SHIFT) : 0);
	out_uint8(s, v2 ? RDP_ORDER_RAW_BMPCACHE2 : RDP_ORDER_RAW_BMPCACHE);
	if (!v2)
		out_uint16_le(s, 0);
	out_uint8(s, 2);
	out_uint8(s, 1);
	if (v2)
	{
		out_uint16_be(s, 6);
		out_uint8(s, 0);
	}
	else
	{
		out_uint8(s, 24);
		out_uint16_le(s, 6);
		out_uint16_le(s, 0);
	}
	uint8 *width = buf + (v2 ? 6 : 8);
	s->end = buf + sizeof(buf);
	s->p = buf;
	/* A width inconsistent with the declared payload must be rejected. */
	*width = 3;
	if (!setjmp(rejected))
	{
		process_orders(s, 1);
		assert(0);
	}
	/* A reader may not borrow a byte from the following order. */
	s->p = buf;
	*width = 2;
	buf[1]--;
	if (!setjmp(rejected))
	{
		process_orders(s, 1);
		assert(0);
	}
}

static RD_NTSTATUS
rename_file(RD_NTHANDLE handle, const char *name)
{
	uint8 buf[128] = { 0 };
	struct stream request = { .data = buf, .p = buf + 30, .size = sizeof(buf) };
	STREAM s = &request;
	out_uint32_le(s, 2 * strlen(name));
	while (*name)
	{
		out_uint16_le(s, *name);
		name++;
	}
	s_mark_end(s);
	s->p = buf;
	return disk_set_information(handle, FileRenameInformation, s, NULL);
}

static void
test_rename(void)
{
	char dir[] = "./tests/share-XXXXXX";
	char source[] = "/source";
	RD_NTHANDLE handle;
	strcpy(g_codepage, "UTF-8");
	assert(mkdtemp(dir) && !chdir(dir));
	assert(!mkdir("share", 0700) && !mkdir("share/folder", 0700));
	assert(!symlink("..", "share/link"));
	g_rdpdr_device[0].local_path = "share";
	assert(disk_fns.create(0, GENERIC_WRITE, 0, CREATE_NEW, 0, source, &handle) == RD_STATUS_SUCCESS);
	assert(rename_file(handle, "..\\outside") == RD_STATUS_ACCESS_DENIED);
	assert(rename_file(handle, "\\folder\\..\\..\\outside") == RD_STATUS_ACCESS_DENIED);
	assert(rename_file(handle, "\\link\\outside") == RD_STATUS_ACCESS_DENIED);
	assert(access("outside", F_OK) != 0 && !access("share/source", F_OK));
	assert(rename_file(handle, "\\folder\\inside") == RD_STATUS_SUCCESS);
	assert(!access("share/folder/inside", F_OK));
	assert(rename_file(handle, "renamed") == RD_STATUS_SUCCESS);
	assert(disk_fns.close(handle) == RD_STATUS_SUCCESS);
	assert(!unlink("share/renamed") && !unlink("share/link"));
	assert(!rmdir("share/folder") && !rmdir("share"));
	assert(!chdir("../..") && !rmdir(dir));
}

int
main(int argc, char **argv)
{
	(void) argc; (void) argv;
	test_planes();
	test_streams();
	test_cache_order(False);
	test_cache_order(True);
	test_rename();
	puts("Bitmap, MPPC, stream and drive rename bounds PASS");
	return 0;
}
